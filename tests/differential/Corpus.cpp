// SPDX-License-Identifier: Apache-2.0
#include "Corpus.hpp"

#include <core/Assert.hpp>
#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "Arguments.hpp"
#include "Comparison.hpp"
#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include "ProcessRunner.hpp"
#include "Reach.hpp"
#include "WasmtimeOracle.hpp"
#include <isoline/binary/Types.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::differential
{

namespace
{
    /// The traps of Isoline's own limits, which Wasmtime's limits do not match: a call that ends on one
    /// is not compared with the oracle.
    constexpr auto OwnLimitTraps = std::to_array<runtime::TrapCode>({
        runtime::TrapCode::StepLimitExceeded,
        runtime::TrapCode::CallStackExhausted,
        runtime::TrapCode::ExceptionLimitExceeded,
        runtime::TrapCode::Interrupted,
        runtime::TrapCode::StackBoundsUnavailable,
        runtime::TrapCode::WaiterLimitExceeded,
        runtime::TrapCode::WaitNotAllowed,
        runtime::TrapCode::AllocationLimitExceeded,
    });

    struct LaneName
    {
        Lane lane;
        std::string_view name;
    };
    constexpr auto LaneNames = std::to_array<LaneName>({
        { .lane = Lane::Deterministic, .name = "deterministic" },
        { .lane = Lane::Production, .name = "production" },
    });

    struct NansName
    {
        ModuleNans nans;
        std::string_view name;
    };
    constexpr auto NansNames = std::to_array<NansName>({
        { .nans = ModuleNans::Arbitrary, .name = "arbitrary" },
        { .nans = ModuleNans::Canonical, .name = "canonical" },
    });

    /// The keys of a policy file, in its order.
    constexpr auto LaneKey = std::string_view { "lane" };
    constexpr auto NansKey = std::string_view { "nans" };

    [[nodiscard]] bool endsOnOwnLimit(CallOutcome const& outcome,
                                      runtime::GrowthRecord const& growth) noexcept
    {
        if (growth.memory() || growth.table())
            return true;
        auto const* abrupt = std::get_if<runtime::Abrupt>(&outcome);
        if (abrupt == nullptr)
            return false;
        auto const* trap = std::get_if<runtime::Trap>(abrupt);
        return trap != nullptr && std::ranges::find(OwnLimitTraps, trap->code) != OwnLimitTraps.end();
    }

    /// Whether a fresh instance ran the call, or the store's limits refused the instantiation.
    enum class FreshInstance : uint8_t
    {
        Ran,
        RefusedForLimits,
    };

    /// Isoline's outcome of one export call on a fresh instance of the reference interpreter.
    struct FreshCall
    {
        CallOutcome outcome;
        runtime::GrowthRecord growth;
        std::vector<runtime::Value> args;
        FreshInstance instance = FreshInstance::Ran; ///< Whether the call ran.
    };

    [[nodiscard]] FreshCall callFresh(std::shared_ptr<validate::ValidatedModule const> const& validated,
                                      std::string_view name,
                                      binary::FuncType const& type,
                                      std::span<std::byte const> seed,
                                      uint64_t ordinal)
    {
        auto allocator = runtime::HeapMemoryAllocator {};
        auto store = runtime::Store { FuzzLimits, runtime::StoreServices { .allocator = allocator } };
        auto executor = reference::ReferenceInterpreter {};
        auto call = FreshCall {};
        auto const instantiated = runtime::instantiateReporting(store, executor, validated, nullptr, {});
        if (!instantiated.instance)
        {
            auto const& error = instantiated.instance.error();
            if (auto const* trap = std::get_if<runtime::Trap>(&error))
                call.outcome = runtime::Abrupt { *trap };
            else if (auto const* thrown = std::get_if<runtime::Thrown>(&error))
                call.outcome = runtime::Abrupt { *thrown };
            else
                call.instance = FreshInstance::RefusedForLimits;
            call.growth = instantiated.refusedGrowth;
            return call;
        }
        auto const& instance = store.moduleInstance(*instantiated.instance);
        auto const exported = std::ranges::find(
            instance.exports, name, [](auto const& entry) { return std::string_view { entry.first }; });
        auto context = ArgumentContext {};
        if (!instance.memories.empty())
            context.memoryBytes = store.memory(instance.memories.front()).bytes().size();
        auto stream = ArgumentStream { seed, ordinal };
        call.args = argumentsFor(stream, type.params, context, ArgumentFloats::Any);
        auto results = std::vector<runtime::Value>(type.results.size());
        auto const invoked =
            runtime::invokeChecked(store, executor, exported->second.address, call.args, results);
        if (invoked.outcome)
            call.outcome = std::move(results);
        else
            call.outcome = invoked.outcome.error();
        call.growth = invoked.refusedGrowth;
        return call;
    }
} // namespace

std::array<std::byte, 8> seedBytes(uint64_t seed) noexcept
{
    auto bytes = std::array<std::byte, 8> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        bytes[index] = static_cast<std::byte>(seed >> (8 * index));
    return bytes;
}

InterruptionPlan interruptionFor(std::span<std::byte const> seed) noexcept
{
    auto stream = ArgumentStream { seed, ~uint64_t { 0 } };
    auto const poll = 1 + (stream.next() % MaxInterruptPoll);
    return InterruptionPlan { .interruptAtPoll = poll, .exportPick = stream.next() };
}

std::string_view nameOf(Lane lane) noexcept
{
    return std::ranges::find(LaneNames, lane, &LaneName::lane)->name;
}

std::optional<ModuleNans> nansNamed(std::string_view name) noexcept
{
    auto const row = std::ranges::find(NansNames, name, &NansName::name);
    if (row == NansNames.end())
        return std::nullopt;
    return row->nans;
}

std::string_view nameOf(ModuleNans nans) noexcept
{
    return std::ranges::find(NansNames, nans, &NansName::nans)->name;
}

std::filesystem::path policyPathOf(std::filesystem::path const& module)
{
    auto path = module;
    path.replace_extension(".policy");
    return path;
}

std::string describe(RegressionPolicy const& policy)
{
    return std::format("{} {}\n{} {}\n", LaneKey, nameOf(policy.lane), NansKey, nameOf(policy.nans));
}

std::expected<RegressionPolicy, std::string> parsePolicy(std::string_view text)
{
    auto lane = std::optional<Lane> {};
    auto nans = std::optional<ModuleNans> {};
    for (auto const line: std::views::split(text, '\n'))
    {
        auto const entry = std::string_view { line.begin(), line.end() };
        if (entry.empty())
            continue;
        auto const space = entry.find(' ');
        auto const key = entry.substr(0, space);
        auto const value = space == std::string_view::npos ? std::string_view {} : entry.substr(space + 1);
        if (key == LaneKey && !lane)
            lane = laneNamed(value);
        else if (key == NansKey && !nans)
            nans = nansNamed(value);
        else
            return std::unexpected { std::format("unknown or repeated line '{}'", entry) };
        if ((key == LaneKey && !lane) || (key == NansKey && !nans))
            return std::unexpected { std::format("no such value: '{}'", entry) };
    }
    if (!lane || !nans)
        return std::unexpected { std::string { "it needs a lane line and a nans line" } };
    return RegressionPolicy { .lane = *lane, .nans = *nans };
}

std::expected<RegressionPolicy, std::string> readPolicy(std::filesystem::path const& module)
{
    auto const path = policyPathOf(module);
    if (!std::filesystem::is_regular_file(path))
        return std::unexpected { std::format("{}: no policy file {}", module.string(), path.string()) };
    auto const text = core::readFileAsString(path);
    return parsePolicy(text).transform_error(
        [&](std::string const& error) { return std::format("{}: {}", path.string(), error); });
}

std::expected<std::vector<CorpusModule>, std::string> regressionModules(
    std::filesystem::path const& directory)
{
    auto modules = corpusModules(directory, ModuleNans::Arbitrary);
    for (auto& module: modules)
    {
        auto const policy = readPolicy(module.path);
        if (!policy)
            return std::unexpected { policy.error() };
        module.nans = policy->nans;
    }
    return modules;
}

std::optional<Lane> laneNamed(std::string_view name) noexcept
{
    auto const row = std::ranges::find(LaneNames, name, &LaneName::name);
    if (row == LaneNames.end())
        return std::nullopt;
    return row->lane;
}

std::string_view describe(Applicability applicability) noexcept
{
    switch (applicability)
    {
        case Applicability::Compared: return "compared";
        case Applicability::Invalid: return "it does not decode or validate";
        case Applicability::UnsupportedImport:
            return "an import's type is one the recording host cannot satisfy";
    }
    return "?";
}

std::string_view describe(ObservationMode mode) noexcept
{
    return mode == ObservationMode::Observed ? "observed" : "unobserved";
}

std::string_view describe(OracleVerdict verdict) noexcept
{
    switch (verdict)
    {
        case OracleVerdict::Agrees: return "agrees";
        case OracleVerdict::Disagrees: return "disagrees";
        case OracleVerdict::NotCompared: return "not compared";
    }
    return "?";
}

std::expected<std::vector<std::byte>, std::string> readModule(std::filesystem::path const& path)
{
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    if (!text)
        return std::unexpected { text.error() };
    if (path.extension() == ".wat")
    {
        auto compiled = text::compileText(*text, text::TextLimits {});
        if (!compiled)
            return std::unexpected { std::format("{}: does not compile", path.string()) };
        return std::move(*compiled);
    }
    auto bytes = std::vector<std::byte>(text->size());
    std::ranges::transform(
        *text, bytes.begin(), [](char character) { return static_cast<std::byte>(character); });
    return bytes;
}

std::filesystem::path canonicalTwinPathOf(std::filesystem::path const& module)
{
    auto twin = module;
    twin.replace_extension(".canonical.wasm");
    return twin;
}

std::vector<CorpusModule> corpusModules(std::filesystem::path const& directory, ModuleNans nans)
{
    auto modules = std::vector<CorpusModule> {};
    auto error = std::error_code {};
    for (auto const& entry: std::filesystem::directory_iterator { directory, error })
    {
        if (entry.path().extension() != ".wasm")
            continue;
        auto const stem = entry.path().stem().string();
        auto seed = uint64_t {};
        auto const [end, parsed] = std::from_chars(stem.data(), stem.data() + stem.size(), seed);
        if (parsed != std::errc {} || end != stem.data() + stem.size())
            continue;
        auto twin = canonicalTwinPathOf(entry.path());
        modules.push_back(CorpusModule { .path = entry.path(),
                                         .seed = seed,
                                         .nans = nans,
                                         .canonicalTwin = std::filesystem::is_regular_file(twin, error)
                                                              ? std::optional { std::move(twin) }
                                                              : std::nullopt });
    }
    std::ranges::sort(modules, {}, &CorpusModule::seed);
    return modules;
}

std::vector<OracleComparison> compareWithOracle(WasmtimeOracle const& oracle,
                                                std::span<std::byte const> module,
                                                std::span<std::byte const> seed)
{
    auto comparisons = std::vector<OracleComparison> {};
    auto const validated = loadForComparison(module);
    if (!validated || !(*validated)->module().imports.empty())
        return comparisons;
    auto const& decoded = (*validated)->module();
    auto ordinal = uint64_t { 0 };
    for (auto const& entry: decoded.exports)
    {
        if (entry.kind != binary::ExternKind::Func)
            continue;
        auto const& type = decoded.funcType(decoded.functions[entry.index]);
        if (!isOracleEligible(decoded, type))
            continue;
        auto& comparison = comparisons.emplace_back(OracleComparison { .exportName = entry.name,
                                                                       .verdict = OracleVerdict::NotCompared,
                                                                       .detail = {},
                                                                       .error = std::nullopt });
        auto const call = callFresh(*validated, entry.name, type, seed, ordinal++);
        if (call.instance == FreshInstance::RefusedForLimits || endsOnOwnLimit(call.outcome, call.growth))
        {
            comparison.detail = std::format("Isoline ended on its own limit: {}", describe(call.outcome));
            continue;
        }
        comparison.isoline = std::holds_alternative<runtime::Abrupt>(call.outcome) ? CallEnding::Abruptly
                                                                                   : CallEnding::WithResults;
        auto const answer = oracle.call(module, entry.name, call.args);
        if (!answer)
        {
            comparison.error = answer.error().kind;
            comparison.detail = std::format("no answer ({}): {}",
                                            OracleErrorRows[std::to_underlying(answer.error().kind)].name,
                                            answer.error().detail);
            continue;
        }
        comparison.verdict =
            agreesWithOracle(*answer, call.outcome) ? OracleVerdict::Agrees : OracleVerdict::Disagrees;
        comparison.detail = std::format("arguments {}: Isoline {}, Wasmtime {}",
                                        describe(std::span<runtime::Value const> { call.args }),
                                        describe(call.outcome),
                                        describe(*answer));
    }
    return comparisons;
}

std::span<CorpusModule const> shardOf(std::span<CorpusModule const> modules,
                                      std::size_t shard,
                                      std::size_t shards) noexcept
{
    auto const begin = modules.size() * shard / shards;
    auto const end = modules.size() * (shard + 1) / shards;
    return modules.subspan(begin, end - begin);
}

uint64_t ReplayTally::harnessFaults() const noexcept
{
    auto faults = uint64_t { 0 };
    for (auto const& row: OracleErrorRows)
    {
        if (row.fault == OracleFault::HarnessFault)
            faults += oracleErrors[std::to_underlying(row.kind)];
    }
    return faults;
}

namespace
{
    /// Records @p divergence of @p path in @p lane, with its reproducer.
    void recordDivergence(ReplayTally& tally,
                          CorpusModule const& module,
                          Lane lane,
                          Divergence const& divergence)
    {
        auto const& path = module.path;
        tally.divergences.push_back(std::format("{}: {} diverges in {}: expected {}, got {}\n  reproduce: "
                                                "isoline-differential-replay {} {} --lane {} --nans {}",
                                                path.string(),
                                                divergence.participant,
                                                divergence.field,
                                                divergence.expected,
                                                divergence.actual,
                                                path.string(),
                                                module.seed,
                                                nameOf(lane),
                                                nameOf(module.nans)));
    }

    /// Replays the canonical twin of @p entry in lane 2 (@p second), exactly: ModuleNans::Canonical, the
    /// twin's own reference observed, as the twin is another module than the one lane 1 observed. A twin that
    /// cannot be read, or that Isoline does not compare although wasm-tools validated it, is recorded as a
    /// divergence.
    void replayCanonicalTwin(ReplayTally& tally, CorpusModule const& entry, DifferentialRunner const& second)
    {
        auto const twin =
            CorpusModule { .path = *entry.canonicalTwin, .seed = entry.seed, .nans = ModuleNans::Canonical };
        auto const module = readModule(twin.path);
        if (!module)
        {
            tally.divergences.push_back(std::format("{}: {}", twin.path.string(), module.error()));
            return;
        }
        auto const bytes = seedBytes(twin.seed);
        auto const observations = second.observe(*module, bytes);
        if (!observations)
        {
            tally.divergences.push_back(std::format("{}: the canonical twin is not compared: {}",
                                                    twin.path.string(),
                                                    describe(observations.error())));
            return;
        }
        if (auto const outcome = second.compare(*module, bytes, *observations, twin.nans); !outcome)
            recordDivergence(tally, twin, Lane::Production, outcome.error());
    }

    /// The first participant's observation in @p mode, which a successful observe() holds for each mode: one
    /// without fails the Require instead of reading through a null observation.
    [[nodiscard]] ParticipantObservation const& firstIn(std::span<ParticipantObservation const> observations,
                                                        ObservationMode mode)
    {
        auto const found = std::ranges::find(observations, mode, &ParticipantObservation::mode);
        Require(found != observations.end());
        return *found;
    }
} // namespace

ReplayTally replayCorpus(std::span<CorpusModule const> modules,
                         ReplayScope const& scope,
                         WasmtimeOracle const* oracle,
                         std::vector<Participant> (*participants)(Lane))
{
    auto tally = ReplayTally {};
    auto const firstParticipants = participants(Lane::Deterministic);
    auto const secondParticipants = participants(Lane::Production);
    for (auto const& entry: modules)
    {
        auto const& path = entry.path;
        auto const seed = entry.seed;
        auto const nans = entry.nans;
        auto const module = readModule(path);
        if (!module)
        {
            tally.divergences.push_back(std::format("{}: {}", path.string(), module.error()));
            continue;
        }
        auto const bytes = seedBytes(seed);
        auto const plan = interruptionFor(bytes);
        auto const first = DifferentialRunner { firstParticipants, Lane::Deterministic, FuzzLimits, plan };
        auto const observations = first.observe(*module, bytes);
        if (!observations)
        {
            ++tally.modules[std::to_underlying(observations.error())];
            continue;
        }
        ++tally.modules[std::to_underlying(Applicability::Compared)];
        if (auto const& unobserved = firstIn(*observations, ObservationMode::Unobserved);
            unobserved.observation)
            tally.calls += unobserved.observation->calls.size();
        if (auto const& observed = firstIn(*observations, ObservationMode::Observed); observed.observation)
            tally.reach.add(*observed.observation);
        if (auto const outcome = first.compare(*module, bytes, *observations, nans); !outcome)
            recordDivergence(tally, entry, Lane::Deterministic, outcome.error());
        if (!isSampled(seed, scope))
            continue;
        ++tally.sampled;

        auto const second = DifferentialRunner { secondParticipants, Lane::Production, FuzzLimits, plan };
        if (entry.canonicalTwin)
        {
            ++tally.twins;
            replayCanonicalTwin(tally, entry, second);
        }
        else
        {
            // Lane 2 reuses the reference's observations: it runs the validated module itself, whatever the
            // lane.
            auto const reference =
                std::vector<ParticipantObservation> { firstIn(*observations, ObservationMode::Unobserved),
                                                      firstIn(*observations, ObservationMode::Observed) };
            if (auto const secondObservations = second.observe(*module, bytes, reference))
            {
                if (auto const outcome = second.compare(*module, bytes, *secondObservations, nans); !outcome)
                    recordDivergence(tally, entry, Lane::Production, outcome.error());
            }
        }
        if (oracle == nullptr)
            continue;
        for (auto const& comparison: compareWithOracle(*oracle, *module, bytes))
        {
            ++tally.verdicts[std::to_underlying(comparison.verdict)];
            if (comparison.error)
                ++tally.oracleErrors[std::to_underlying(*comparison.error)];
            if (comparison.error == OracleErrorKind::Refused && comparison.isoline == CallEnding::WithResults)
                ++tally.refusedWhileIsolineReturned;
            if (comparison.verdict == OracleVerdict::Disagrees
                || (comparison.error
                    && OracleErrorRows[std::to_underlying(*comparison.error)].fault
                           == OracleFault::HarnessFault))
                tally.divergences.push_back(
                    std::format("{}: Wasmtime {} on {}: {}\n  reproduce: "
                                "isoline-differential-replay {} {} --oracle <wasmtime>",
                                path.string(),
                                comparison.verdict == OracleVerdict::Disagrees ? "disagrees" : "fails",
                                comparison.exportName,
                                comparison.detail,
                                path.string(),
                                seed));
        }
    }
    return tally;
}

std::string describe(ReplayTally const& tally)
{
    auto text = std::format("modules: compared {}, invalid {}, unsupported import {}; calls {}; sampled {} "
                            "(canonical twins {})\n",
                            tally.modules[std::to_underlying(Applicability::Compared)],
                            tally.modules[std::to_underlying(Applicability::Invalid)],
                            tally.modules[std::to_underlying(Applicability::UnsupportedImport)],
                            tally.calls,
                            tally.sampled,
                            tally.twins);
    text += std::format("oracle: agrees {}, disagrees {}, not compared {}; no answer:",
                        tally.verdicts[std::to_underlying(OracleVerdict::Agrees)],
                        tally.verdicts[std::to_underlying(OracleVerdict::Disagrees)],
                        tally.verdicts[std::to_underlying(OracleVerdict::NotCompared)]);
    for (auto const& row: OracleErrorRows)
        text += std::format(" {} {},", row.name, tally.oracleErrors[std::to_underlying(row.kind)]);
    text += std::format(" refused while Isoline returned results {}", tally.refusedWhileIsolineReturned);
    text += std::format("\nreached: {}\ndivergences: {}\n", describe(tally.reach), tally.divergences.size());
    return text;
}

} // namespace isoline::differential
