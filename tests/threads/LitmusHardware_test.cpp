// SPDX-License-Identifier: Apache-2.0
//
// The T3 litmus rows (P21 D10, D16): each row of Litmus.hpp on real threads, in compiled production code,
// through the in-guest iteration harness LitmusHarness.wat, ISOLINE_LITMUS_ITERATIONS times (LitmusIterations
// unless set; the campaign sets 10^8), on every CPU feature set the host has (CompiledFeatureSets.hpp): no
// outcome that sequential consistency forbids may show. Native hardware only, since qemu's TCG does not model
// weak ordering: tests/threads registers them where no emulator runs the tests.
#include <core/Environment.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "CompiledFeatureSets.hpp"
#include "Litmus.hpp"
#include "ScheduledGuests.hpp"
#include <isoline/HostArchitecture.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledExecutor.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::HeapMemoryAllocator;
using isoline::api::Instance;
using isoline::api::MemoryType;
using isoline::api::SharedMemory;
using isoline::api::Store;
using isoline::compiler::machine::CpuFeatures;
using isoline::testing::compiledFeatureSetsOf;
using isoline::testing::LitmusAgent;
using isoline::testing::LitmusRow;
using isoline::testing::litmusRows;
using isoline::testing::threads::callExport;
using isoline::testing::threads::importsOf;
using isoline::testing::threads::loadText;

namespace
{

/// How many iterations a row runs unless ISOLINE_LITMUS_ITERATIONS says otherwise: CI's budget (D16).
constexpr auto LitmusIterations = uint32_t { 1'000'000 };

/// How long the agents of one row may take on the wall clock per LitmusDeadlineIterations iterations (and
/// at least) before they are interrupted and it fails: far beyond what a loaded host takes, whose barrier
/// then parks the agents. Native arm64 runs 10^6 iterations of a row in one to two seconds.
constexpr auto LitmusDeadline = std::chrono::minutes { 10 };
constexpr auto LitmusDeadlineIterations = uint64_t { 10'000'000 };

/// The harness's shape limits (LitmusHarness.wat): each agent's results take 8 bytes of a slot's 32, and an
/// outcome is two bits per value in a histogram of 256.
constexpr auto MaximumAgents = std::size_t { 4 };
constexpr auto MaximumResults = uint32_t { 2 };
constexpr auto AgentResultBytes = std::size_t { 8 };
constexpr auto ResultBytes = uint32_t { 4 };
constexpr auto ValueBits = 2U;
constexpr auto MaximumValues = std::size_t { 4 };

/// The iterations each row runs: ISOLINE_LITMUS_ITERATIONS, or LitmusIterations. Anything but a whole
/// number from 1 to 2^32 - 1 (the harness counts in an i32) fails the test rather than running another
/// budget.
[[nodiscard]] uint32_t litmusIterations()
{
    auto const named = core::LiveEnvironment {}.get("ISOLINE_LITMUS_ITERATIONS");
    if (!named || named->empty())
        return LitmusIterations;
    auto iterations = uint64_t { 0 };
    auto const* const end = named->data() + named->size();
    auto const [parsed, error] = std::from_chars(named->data(), end, iterations);
    INFO("ISOLINE_LITMUS_ITERATIONS=" << *named);
    REQUIRE(error == std::errc {});
    REQUIRE(parsed == end);
    REQUIRE(iterations >= 1);
    REQUIRE(iterations <= std::numeric_limits<uint32_t>::max());
    return static_cast<uint32_t>(iterations);
}

/// How long the agents of a run of @p iterations iterations may take: LitmusDeadline per started
/// LitmusDeadlineIterations.
[[nodiscard]] std::chrono::minutes litmusDeadlineOf(uint32_t iterations)
{
    auto const units =
        std::max(uint64_t { 1 }, (iterations + LitmusDeadlineIterations - 1) / LitmusDeadlineIterations);
    return LitmusDeadline * static_cast<int64_t>(units);
}

/// LitmusHarness.wat with each {{name}} of @p fills replaced by its text.
[[nodiscard]] std::string harnessWith(std::span<std::pair<std::string_view, std::string> const> fills)
{
    auto const read = core::platform::NativeFileSystem::instance().readFile(ISOLINE_LITMUS_HARNESS);
    REQUIRE(read.has_value());
    auto text = *read;
    for (auto const& [name, fill]: fills)
    {
        auto const placeholder = std::format("{{{{{}}}}}", name);
        for (auto at = text.find(placeholder); at != std::string::npos; at = text.find(placeholder, at))
        {
            text.replace(at, placeholder.size(), fill);
            at += fill.size();
        }
    }
    REQUIRE_FALSE(text.contains("{{"));
    return text;
}

/// The outcome expression of @p row for the harness's {{outcome}}: two bits per value (each through the
/// harness's $field, which counts one that does not fit), every agent's results in agent order (at $results,
/// 8 bytes an agent), then the final words (at $slot).
[[nodiscard]] std::string outcomeExpressionOf(LitmusRow const& row)
{
    auto expression = std::string { "(i32.const 0)" };
    auto const append = [&](std::string_view load) {
        expression = std::format("(i32.or (i32.shl {} (i32.const {})) {})", expression, ValueBits, load);
    };
    for (auto const agent: std::views::iota(std::size_t { 0 }, row.agents.size()))
        for (auto const value: std::views::iota(0U, row.agents[agent].results))
            append(std::format("(call $field (i32.load offset={} (local.get $results)))",
                               (agent * AgentResultBytes) + (std::size_t { value } * ResultBytes)));
    for (auto const word: row.finalWords)
        append(std::format("(call $field (i32.load offset={} (local.get $slot)))", word));
    return expression;
}

/// The harness for agent @p agent of @p row.
[[nodiscard]] std::string harnessOf(LitmusRow const& row, LitmusAgent const& agent)
{
    auto results = std::string {};
    auto locals = std::string {};
    auto pops = std::string {};
    auto stores = std::string {};
    for (auto const value: std::views::iota(0U, agent.results))
    {
        results += " i32";
        locals += std::format(" (local $r{} i32)", value);
        pops.insert(0, std::format("(local.set $r{}) ", value));
        stores += std::format(
            "(i32.store offset={} (local.get $out) (local.get $r{})) ", value * ResultBytes, value);
    }
    auto const fills = std::to_array<std::pair<std::string_view, std::string>>({
        { "last", std::to_string(row.agents.size() - 1) },
        { "results", results.empty() ? std::string {} : std::format("(result{})", results) },
        { "body", agent.body },
        { "locals", locals },
        { "store", pops + stores },
        { "outcome", outcomeExpressionOf(row) },
    });
    return harnessWith(fills);
}

/// How many values an outcome of @p row has: every agent's results, then the final words.
[[nodiscard]] std::size_t valuesOf(LitmusRow const& row)
{
    auto values = row.finalWords.size();
    for (auto const& agent: row.agents)
        values += agent.results;
    return values;
}

/// The compiled engine with threads in production code for the CPU features @p features.
[[nodiscard]] Engine litmusEngine(CpuFeatures features)
{
    auto config =
        EngineConfig { .features = isoline::api::compiledPart(FeatureSet::wasm3().with(Feature::Threads)),
                       .engine = ExecutionEngine::Compiled };
    config.cpuFeatures = features;
    return Engine { std::move(config) };
}

/// How the agents of a run ended.
enum class LitmusEnd : uint8_t
{
    Stalled,  ///< One did not return within litmusDeadlineOf() its iterations, or trapped.
    Finished, ///< Every one returned.
};

/// What one run of a row showed: how often each outcome showed, and how its agents ended.
struct LitmusRun
{
    std::map<std::vector<uint32_t>, uint64_t> outcomes; ///< Each outcome seen, and how often.
    /// How many values did not fit their two bits (counted by the harness's $field), and how many iterations
    /// landed in a bucket beyond the row's values: both a wrong load, never an outcome.
    uint64_t outOfRange = 0;
    LitmusEnd end = LitmusEnd::Stalled; ///< How its agents ended.
};

/// Runs @p row's agents on real threads, each its harness for @p iterations iterations, in code for
/// @p features, and reads the histogram back.
[[nodiscard]] LitmusRun runOnHardware(LitmusRow const& row, CpuFeatures features, uint32_t iterations)
{
    REQUIRE(row.agents.size() <= MaximumAgents);
    REQUIRE(valuesOf(row) <= MaximumValues);
    auto const engine = litmusEngine(features);
    auto created = SharedMemory::create(
        engine, MemoryType { .limits = { .min = 3, .max = 3 }, .sharing = isoline::binary::Sharing::Shared });
    REQUIRE(created.has_value());
    auto memory = std::move(*created);
    auto const imports = importsOf(memory);

    auto allocator = HeapMemoryAllocator {};
    auto stores = std::deque<Store> {};
    auto instances = std::vector<Instance> {};
    for (auto const& agent: row.agents)
    {
        REQUIRE(agent.results <= MaximumResults);
        auto& store = stores.emplace_back(engine, allocator);
        auto instance = store.instantiate(loadText(engine, harnessOf(row, agent)), imports);
        REQUIRE(instance.has_value());
        instances.push_back(*instance);
    }
    auto const slotBytes = stores.front().globalValue(*instances.front().global("slotBytes"));
    REQUIRE(slotBytes.has_value());
    REQUIRE(std::get<isoline::api::I32>(*slotBytes).bits >= isoline::testing::LitmusY + 4);

    // Each agent on a thread of its own; past the deadline every store is interrupted.
    auto mutex = std::mutex {};
    auto changed = std::condition_variable {};
    auto ended = std::size_t { 0 };
    auto threads = std::vector<std::thread> {};
    auto outcomes = std::vector<std::optional<isoline::testing::threads::CallOutcome>>(row.agents.size());
    for (auto const agent: std::views::iota(std::size_t { 0 }, row.agents.size()))
        threads.emplace_back([&, agent] {
            outcomes[agent] = callExport(
                instances[agent],
                "run",
                { isoline::api::I32 { static_cast<uint32_t>(agent) }, isoline::api::I32 { iterations } });
            auto const lock = std::scoped_lock { mutex };
            ++ended;
            changed.notify_all();
        });
    auto run = LitmusRun {};
    {
        auto lock = std::unique_lock { mutex };
        if (changed.wait_for(lock, litmusDeadlineOf(iterations), [&] { return ended == row.agents.size(); }))
            run.end = LitmusEnd::Finished;
        else
            for (auto const& store: stores)
                store.interrupter()->interrupt();
    }
    for (auto& thread: threads)
        thread.join();
    for (auto const& outcome: outcomes)
        if (!outcome || !std::holds_alternative<std::vector<uint32_t>>(*outcome))
            run.end = LitmusEnd::Stalled;

    // The histogram, decoded: each bucket's index is its outcome, two bits a value, the first value highest.
    auto const histogram = stores.front().globalValue(*instances.front().global("histogram"));
    auto const buckets = stores.front().globalValue(*instances.front().global("outcomes"));
    REQUIRE(histogram.has_value());
    REQUIRE(buckets.has_value());
    auto counts = std::vector<uint64_t>(std::get<isoline::api::I32>(*buckets).bits);
    auto bytes = std::vector<std::byte>(counts.size() * sizeof(uint64_t));
    REQUIRE(memory.read(std::get<isoline::api::I32>(*histogram).bits, bytes));
    std::memcpy(counts.data(), bytes.data(), bytes.size());
    auto const outOfRange = stores.front().globalValue(*instances.front().global("outOfRange"));
    REQUIRE(outOfRange.has_value());
    run.outOfRange = memory.atomicLoad<uint64_t>(std::get<isoline::api::I32>(*outOfRange).bits).value_or(0);
    auto const values = valuesOf(row);
    auto const reachable = std::size_t { 1 } << (values * ValueBits);
    for (auto const index: std::views::iota(std::size_t { 0 }, counts.size()))
    {
        if (counts[index] == 0)
            continue;
        if (index >= reachable)
        {
            run.outOfRange += counts[index];
            continue;
        }
        auto outcome = std::vector<uint32_t>(values);
        for (auto const value: std::views::iota(std::size_t { 0 }, values))
            outcome[values - 1 - value] =
                static_cast<uint32_t>(index >> (value * ValueBits)) & ((1U << ValueBits) - 1);
        run.outcomes[outcome] += counts[index];
    }
    return run;
}

/// The outcome as text: "0,1".
[[nodiscard]] std::string describe(std::vector<uint32_t> const& outcome)
{
    auto text = std::string {};
    for (auto const value: outcome)
        text += std::format("{}{}", text.empty() ? "" : ",", value);
    return text;
}

/// The histogram of a run as text: "0,1: 400; 1,0: 600".
[[nodiscard]] std::string describe(LitmusRun const& run)
{
    auto text = std::string {};
    for (auto const& [outcome, count]: run.outcomes)
        text += std::format("{}{}: {}", text.empty() ? "" : "; ", describe(outcome), count);
    return text;
}

/// The row named @p name of litmusRows().
[[nodiscard]] LitmusRow const& rowNamed(std::string_view name)
{
    auto const& rows = litmusRows();
    auto const row = std::ranges::find(rows, name, &LitmusRow::name);
    REQUIRE(row != rows.end());
    return *row;
}

/// Runs the row named @p name on every CPU feature set the host has: every iteration ends, and only outcomes
/// SC allows show.
void requireOnlyAllowedOutcomes(std::string_view name)
{
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("no compiled backend runs code on this host");
    auto const& row = rowNamed(name);
    auto const iterations = litmusIterations();
    for (auto const& set: compiledFeatureSetsOf(isoline::api::HostCpuFeatureProbe {}.features()))
    {
        auto const run = runOnHardware(row, set.features, iterations);
        INFO(row.name << " on " << set.name << ", " << iterations << " iterations: " << describe(run));
        REQUIRE(run.end == LitmusEnd::Finished);
        CHECK(run.outOfRange == 0U);
        auto total = uint64_t { 0 };
        for (auto const& [outcome, count]: run.outcomes)
        {
            INFO("outcome " << describe(outcome) << " (" << count << " times)");
            CHECK(row.allowed.contains(outcome));
            total += count;
        }
        CHECK(total == iterations);
        // What a campaign's ledger records: each row's histogram on each feature set.
        std::cout << std::format(
            "litmus {} on {}: {} iterations: {}\n", row.name, set.name, iterations, describe(run));
    }
}

/// Where the plain-access variant of a row shows an outcome SC forbids through the hardware alone, often
/// enough that the budget sees it: where its control runs (ControlSkips says where it does not).
enum class RelaxedOn : uint8_t
{
    EveryTarget,      ///< x86-64 too: its store buffer lets a load pass an earlier store (SB).
    Arm64,            ///< arm64 only: x86-64's TSO keeps stores in order, and loads in order (MP).
    Arm64ExceptApple, ///< arm64 cores that reorder two plain stores freely, which Apple's do not (2+2W).
};

/// The hosts the controls tell apart: the CPU families whose ordering differs in what a control needs.
enum class LitmusHost : uint8_t
{
    Other,      ///< x86-64, whose TSO keeps stores in order and loads in order, or any other non-arm64 host.
    Arm64,      ///< arm64 cores other than Apple's: the Linux arm64 runners CI and the campaign run on.
    AppleArm64, ///< Apple silicon: arm64 under the Apple ABI (Linux on Apple silicon counts as Arm64).
};

/// The kind of host this test runs on.
[[nodiscard]] constexpr LitmusHost litmusHost()
{
    using isoline::compiler::machine::Architecture;
    using isoline::compiler::machine::OperatingSystemAbi;
    if (isoline::HostArchitecture != Architecture::Arm64)
        return LitmusHost::Other;
    return isoline::HostOperatingSystemAbi == OperatingSystemAbi::Apple ? LitmusHost::AppleArm64
                                                                        : LitmusHost::Arm64;
}

/// A host on which a control does not run, and why: its hardware does not show the outcome within the budget,
/// so a zero would say nothing about the harness.
struct ControlSkip
{
    RelaxedOn where;      ///< The controls it applies to.
    LitmusHost host;      ///< The host they skip on.
    std::string_view why; ///< What Catch2 reports for the skip.
};

/// Why an arm64-only control skips on x86-64.
constexpr auto TsoKeepsOrder = std::string_view {
    "x86-64's TSO keeps stores in order and loads in order: only the compiler could reorder this row"
};

/// Every host a control skips on. Adding a host that cannot show a row's outcome is adding a row.
///
/// 2+2W's relaxed outcome needs one agent's two plain stores to reach memory out of order. The Linux arm64
/// runners (ubuntu-24.04-arm) show it 2,169 and 41,739 times in 10^6 iterations, and 50,592 and 263,358 times
/// in 10^8 (the litmus campaigns of 2026-12-08). Apple's cores keep two plain stores in order all but some
/// 10^-6 to 10^-8 of the time: litmus7 on an M1 and an M2 saw them reordered hundreds of times in 6 x 10^8
/// iterations on the M1 and at most tens on the M2 (V. Nagarajan, "Do Apple M-Series Processors Enforce the
/// Compound Memory Model?", arXiv:2611.21406, section 5.1 and table 3). The macos-15 runner (an M1) showed it
/// once or more in 10^6 iterations in Build run 48405029088 and 0 times in 48452718077, whose SB and MP
/// controls showed theirs 338 and 55 times: the agents ran together there. Missing it at most once in 10^4
/// runs would take 5 x 10^6 to 5 x 10^8 iterations a run, minutes to an hour on that runner.
constexpr auto ControlSkips = std::to_array<ControlSkip>({
    { .where = RelaxedOn::Arm64, .host = LitmusHost::Other, .why = TsoKeepsOrder },
    { .where = RelaxedOn::Arm64ExceptApple, .host = LitmusHost::Other, .why = TsoKeepsOrder },
    { .where = RelaxedOn::Arm64ExceptApple,
      .host = LitmusHost::AppleArm64,
      .why = "Apple's cores reorder two plain stores some 10^-6 to 10^-8 of the time (arXiv:2611.21406), too "
             "rarely for the budget; SB's and MP's controls prove the agents run together here" },
});

// No host skips SB's control: each keeps one that proves its agents run together.
static_assert(std::ranges::none_of(ControlSkips, [](ControlSkip const& skip) {
    return skip.where == RelaxedOn::EveryTarget;
}));

/// @p row with every atomic access made plain, which nothing orders: the harness's control for it.
[[nodiscard]] LitmusRow plainVariantOf(LitmusRow const& row)
{
    auto plain = row;
    for (auto& agent: plain.agents)
        for (auto const& [atomic, unordered]: std::to_array<std::pair<std::string_view, std::string_view>>(
                 { { "i32.atomic.store", "i32.store" }, { "i32.atomic.load", "i32.load" } }))
            for (auto at = agent.body.find(atomic); at != std::string::npos; at = agent.body.find(atomic, at))
                agent.body.replace(at, atomic.size(), unordered);
    return plain;
}

/// The harness's control for the row named @p name: its plain variant, run once on the host's own CPU
/// features, must show an outcome SC forbids within the budget, wherever @p where says the hardware does
/// (on the hosts ControlSkips names for it, it skips).
/// Were the agents never running together, or the barrier ordering the bodies, the row could not fail on
/// hardware, and its passing would prove nothing.
void requireRelaxedOutcomeShows(std::string_view name, RelaxedOn where)
{
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("no compiled backend runs code on this host");
    auto const host = litmusHost();
    if (auto const skip = std::ranges::find_if(
            ControlSkips,
            [&](ControlSkip const& entry) { return entry.where == where && entry.host == host; });
        skip != ControlSkips.end())
        SKIP(skip->why);
    auto const& row = rowNamed(name);
    auto const plain = plainVariantOf(row);
    auto const iterations = litmusIterations();
    auto const run = runOnHardware(plain, isoline::api::HostCpuFeatureProbe {}.features(), iterations);
    INFO(row.name << " (plain), " << iterations << " iterations: " << describe(run));
    REQUIRE(run.end == LitmusEnd::Finished);
    CHECK(run.outOfRange == 0U);
    CHECK(std::ranges::any_of(run.outcomes,
                              [&](auto const& entry) { return !row.allowed.contains(entry.first); }));
    std::cout << std::format("litmus {} (plain): {} iterations: {}\n", row.name, iterations, describe(run));
}

} // namespace

TEST_CASE("Litmus.storeBufferingForbidsBothZero", "[threading][atomics][hardware]")
{
    // SB: both loads reading 0 needs a store buffer a seq-cst store does not drain; x86-64's store is xchg
    // (or mov with mfence) for that.
    requireOnlyAllowedOutcomes("SB");
}

TEST_CASE("Litmus.messagePassingForbidsStaleData", "[threading][atomics][hardware]")
{
    // MP: a reader that saw the flag must see the data; arm64's ldar keeps its two loads in order.
    requireOnlyAllowedOutcomes("MP");
}

TEST_CASE("Litmus.loadBufferingForbidsCycle", "[threading][atomics][hardware]")
{
    // LB: no load may read a store that its own later store caused.
    requireOnlyAllowedOutcomes("LB");
}

TEST_CASE("Litmus.iriwForbidsDisagreement", "[threading][atomics][hardware]")
{
    // IRIW: two readers may not see two independent writes in opposite orders (multi-copy atomicity).
    requireOnlyAllowedOutcomes("IRIW");
}

TEST_CASE("Litmus.twoPlusTwoWForbidsCycle", "[threading][atomics][hardware]")
{
    // 2+2W: the final values may not show each agent's second write before the other's first.
    requireOnlyAllowedOutcomes("2+2W");
}

TEST_CASE("Litmus.harnessSeesRelaxedStoreBuffering", "[threading][hardware]")
{
    // SB with plain accesses: both loads reading 0, on every target (a store buffer).
    requireRelaxedOutcomeShows("SB", RelaxedOn::EveryTarget);
}

TEST_CASE("Litmus.harnessSeesRelaxedMessagePassing", "[threading][hardware]")
{
    // MP with plain accesses: the flag without the data, on arm64 (its loads, and its stores, reorder).
    requireRelaxedOutcomeShows("MP", RelaxedOn::Arm64);
}

TEST_CASE("Litmus.harnessSeesRelaxedTwoPlusTwoW", "[threading][hardware]")
{
    // 2+2W with plain accesses: each agent's second write before the other's first, on arm64 but Apple's.
    requireRelaxedOutcomeShows("2+2W", RelaxedOn::Arm64ExceptApple);
}
