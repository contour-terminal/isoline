// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "FuzzRowOptions.hpp"
#include "FuzzTargets.hpp"
#include "ThreadsLanes.hpp"

using namespace isoline;
using fuzz::FeatureSetName;
using fuzz::FuzzRowOptionsErrorKind;
using fuzz::HostCapability;
using fuzz::ParticipantName;

namespace
{

/// A row of tests/fuzz/targets.txt: its columns by name.
struct TableRow
{
    std::string row;
    std::string participants;
    std::string lane;
    std::string features;
    std::string bounds;
};

/// The rows of tests/fuzz/targets.txt: its first data line names the columns.
[[nodiscard]] std::vector<TableRow> tableRows()
{
    auto file = std::ifstream { std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests/fuzz/targets.txt" };
    REQUIRE(file.good());
    auto columns = std::vector<std::string> {};
    auto rows = std::vector<TableRow> {};
    auto line = std::string {};
    while (std::getline(file, line))
    {
        line = line.substr(0, line.find('#'));
        auto words = std::istringstream { line };
        auto fields = std::vector<std::string> { std::istream_iterator<std::string> { words },
                                                 std::istream_iterator<std::string> {} };
        if (fields.empty())
            continue;
        if (columns.empty())
        {
            columns = fields;
            continue;
        }
        REQUIRE(fields.size() == columns.size());
        auto const field = [&](std::string_view name) {
            auto const at = std::ranges::find(columns, name);
            REQUIRE(at != columns.end());
            return fields[static_cast<std::size_t>(at - columns.begin())];
        };
        rows.push_back(TableRow { .row = field("row"),
                                  .participants = field("participants"),
                                  .lane = field("lane"),
                                  .features = field("feature-set"),
                                  .bounds = field("bounds") });
    }
    return rows;
}

/// The flags a row passes its target, as scripts/fuzz-tables.py writes them.
[[nodiscard]] std::vector<std::string> flagsOf(TableRow const& row)
{
    auto flags = std::vector<std::string> { "-isoline_participants=" + row.participants,
                                            "-isoline_features=" + row.features };
    if (row.lane != "-")
        flags.push_back("-isoline_lane=" + row.lane);
    return flags;
}

[[nodiscard]] auto parse(std::vector<std::string_view> const& arguments)
{
    return fuzz::parseFuzzRowOptions(arguments);
}

/// A host that runs everything: compiled code, guard-page code, no sanitizer, the guard-page target.
constexpr auto EverythingHost = fuzz::ParticipantHost { .sanitizer = "",
                                                        .engines = fuzz::EngineSet::WithGuardPages,
                                                        .compiledCode = HostCapability::Present,
                                                        .guardPageCode = HostCapability::Present };

} // namespace

TEST_CASE("FuzzRowOptions.parsesEveryTableValue")
{
    // Every participants, lane and feature-set value of a differential row of targets.txt parses, and names
    // what the row says: its participants in order, its lane, its feature set.
    auto differentialRows = 0;
    for (auto const& row: tableRows())
    {
        if (row.participants == "-")
            continue;
        ++differentialRows;
        INFO(row.row);
        auto const flags = flagsOf(row);
        auto const arguments = std::vector<std::string_view>(flags.begin(), flags.end());
        auto const options = parse(arguments);
        INFO((options ? std::string {} : options.error().message));
        REQUIRE(options);
        if (row.participants == "every")
            CHECK(options->participants.empty());
        else
        {
            auto spelled = std::vector<std::string_view> {};
            for (auto const name: options->participants)
                spelled.push_back(fuzz::participantNameRow(name).spelling);
            auto expected = std::string {};
            for (auto const name: spelled)
                expected += (expected.empty() ? "" : ",") + std::string { name };
            CHECK(expected == row.participants);
        }
        CHECK(fuzz::featureSetRow(options->features).spelling == row.features);
        CHECK(options->lanes
              == (row.lane == "-"               ? fuzz::LaneSelection::Active
                  : row.lane == "deterministic" ? fuzz::LaneSelection::Deterministic
                                                : fuzz::LaneSelection::Production));
        // And the row's participants run on a host that runs them all, in the row's target.
        auto host = EverythingHost;
        host.engines =
            row.bounds == "guard-pages" ? fuzz::EngineSet::WithGuardPages : fuzz::EngineSet::Explicit;
        CHECK(fuzz::checkParticipants(*options, host));
    }
    CHECK(differentialRows >= 12);
}

TEST_CASE("FuzzRowOptions.unknownValueIsANamedError")
{
    struct Refusal
    {
        std::string_view argument;
        FuzzRowOptionsErrorKind kind;
        std::string_view named;
    };
    for (auto const& refusal: std::to_array<Refusal>({
             { "-isoline_participants=reference,oracle", FuzzRowOptionsErrorKind::UnknownValue, "oracle" },
             { "-isoline_participants=", FuzzRowOptionsErrorKind::UnknownValue, "-isoline_participants" },
             { "-isoline_participants=interpreter", FuzzRowOptionsErrorKind::NoReference, "reference" },
             { "-isoline_participants=interpreter,reference",
               FuzzRowOptionsErrorKind::NoReference,
               "reference" },
             { "-isoline_participants=reference,interpreter,interpreter",
               FuzzRowOptionsErrorKind::RepeatedParticipant,
               "interpreter" },
             { "-isoline_lane=sideways", FuzzRowOptionsErrorKind::UnknownValue, "sideways" },
             { "-isoline_lane=t1", FuzzRowOptionsErrorKind::UnknownValue, "t1" },
             { "-isoline_features=most", FuzzRowOptionsErrorKind::UnknownValue, "most" },
             { "-isoline_colour=red", FuzzRowOptionsErrorKind::UnknownFlag, "-isoline_colour" },
             { "-isoline_lane", FuzzRowOptionsErrorKind::UnknownFlag, "-isoline_lane" },
         }))
    {
        INFO(refusal.argument);
        auto const options = parse({ refusal.argument });
        REQUIRE_FALSE(options);
        CHECK(options.error().kind == refusal.kind);
        CHECK(options.error().message.contains(refusal.named));
    }
    auto const twice = parse({ "-isoline_lane=deterministic", "-isoline_lane=production" });
    REQUIRE_FALSE(twice);
    CHECK(twice.error().kind == FuzzRowOptionsErrorKind::RepeatedFlag);
    CHECK(twice.error().message.contains("-isoline_lane"));
}

TEST_CASE("FuzzRowOptions.leavesLibFuzzerArgumentsAlone")
{
    // libFuzzer's flags, corpus directories and input files are libFuzzer's: the row's flags are read among
    // them.
    auto const options = parse({ "-max_total_time=10",
                                 "-isoline_participants=reference,compiled-explicit",
                                 "out/fuzz/differential",
                                 "-isoline_features=m-contour",
                                 "-handle_segv=0" });
    REQUIRE(options);
    CHECK(options->participants
          == std::vector { ParticipantName::Reference, ParticipantName::CompiledExplicit });
    CHECK(options->features == FeatureSetName::MContour);
    CHECK(options->lanes == fuzz::LaneSelection::Active);
    // None given: every engine of the target, every active lane, each lane's own generator modes.
    auto const none = parse({ "-runs=0" });
    REQUIRE(none);
    CHECK(none->participants.empty());
    CHECK(none->features == FeatureSetName::Full);

    auto const split = fuzz::splitRowFlags(std::vector<std::string_view> {
        "-isoline_lane=production", "crash-1", "-h", "-isoline_features=full" });
    CHECK(split.rowFlags
          == std::vector<std::string_view> { "-isoline_lane=production", "-isoline_features=full" });
    CHECK(split.rest == std::vector<std::string_view> { "crash-1", "-h" });
}

TEST_CASE("FuzzRowOptions.guardOnSanitizerBuildIsRefused")
{
    // A participant the build or the host cannot run is refused at initialization, naming it and why: a row
    // never runs with fewer participants than it names.
    auto const guard = parse({ "-isoline_participants=reference,compiled-guard" });
    REQUIRE(guard);
    CHECK(fuzz::checkParticipants(*guard, EverythingHost));

    auto sanitized = EverythingHost;
    sanitized.sanitizer = "address";
    auto const refused = fuzz::checkParticipants(*guard, sanitized);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().kind == FuzzRowOptionsErrorKind::Unavailable);
    CHECK(refused.error().message.contains("compiled-guard"));
    CHECK(refused.error().message.contains("address"));

    auto explicitTarget = EverythingHost;
    explicitTarget.engines = fuzz::EngineSet::Explicit;
    CHECK_FALSE(fuzz::checkParticipants(*guard, explicitTarget));

    auto withheld = EverythingHost;
    withheld.guardPageCode = HostCapability::Absent;
    CHECK_FALSE(fuzz::checkParticipants(*guard, withheld));

    auto interpreted = EverythingHost;
    interpreted.compiledCode = HostCapability::Absent;
    auto const compiled = parse({ "-isoline_participants=reference,compiled-explicit" });
    REQUIRE(compiled);
    auto const noCode = fuzz::checkParticipants(*compiled, interpreted);
    REQUIRE_FALSE(noCode);
    CHECK(noCode.error().message.contains("compiled-explicit"));
    // The interpreters run everywhere, a sanitizer or not.
    auto const interpreters = parse({ "-isoline_participants=reference,interpreter" });
    REQUIRE(interpreters);
    CHECK(fuzz::checkParticipants(*interpreters, interpreted));
    CHECK(fuzz::checkParticipants(*interpreters, sanitized));
}

TEST_CASE("FuzzRowOptions.guardBringsItsExactPeer")
{
    // The compiled engine on guard pages is compared bit for bit with its exact peer, the compiled engine
    // with explicit checks (DifferentialRunner::compare()), which joins it when the row does not name it.
    CHECK(
        fuzz::expandedParticipants(std::vector { ParticipantName::Reference, ParticipantName::CompiledGuard })
        == std::vector {
            ParticipantName::Reference, ParticipantName::CompiledExplicit, ParticipantName::CompiledGuard });
    CHECK(fuzz::expandedParticipants(std::vector {
              ParticipantName::Reference, ParticipantName::CompiledExplicit, ParticipantName::CompiledGuard })
          == std::vector { ParticipantName::Reference,
                           ParticipantName::CompiledExplicit,
                           ParticipantName::CompiledGuard });
    CHECK(fuzz::expandedParticipants(std::vector { ParticipantName::Reference, ParticipantName::Interpreter })
          == std::vector { ParticipantName::Reference, ParticipantName::Interpreter });
}

TEST_CASE("FuzzRowOptions.rowRunsTheParticipantsItNames")
{
    // The participants a row's runner compares: the reference first, then the engines it names, and nothing
    // else. The interpreter is every available dispatch.
    auto const options = parse({ "-isoline_participants=reference,interpreter" });
    REQUIRE(options);
    auto const selection = fuzz::selectionFor(*options, fuzz::EngineSet::Explicit);
    REQUIRE(selection.participants);
    for (auto const lane: { differential::Lane::Deterministic, differential::Lane::Production })
    {
        auto const participants = selection.participants(lane);
        REQUIRE(participants.size() >= 2);
        CHECK(participants.front().name == "reference");
        for (auto const& participant: participants | std::views::drop(1))
            CHECK(participant.name.starts_with("interpreter."));
    }
    // `every` leaves the engine set's own participants.
    auto const every = parse({ "-isoline_participants=every" });
    REQUIRE(every);
    CHECK_FALSE(fuzz::selectionFor(*every, fuzz::EngineSet::Explicit).participants);
}

TEST_CASE("FuzzRowOptions.threadsLaneFromFlagOrEnvironment")
{
    using isoline::fuzz::selectThreadsLanes;
    using isoline::fuzz::ThreadsLanes;
    using Flags = std::vector<std::string_view>;
    CHECK(selectThreadsLanes({}, std::nullopt).value().size() == ThreadsLanes.size());
    CHECK(selectThreadsLanes({}, "").value().size() == ThreadsLanes.size());
    for (auto const& row: ThreadsLanes)
    {
        CAPTURE(row.name);
        auto const flag = std::format("-isoline_lane={}", row.name);
        auto const expected = std::vector { &row };
        CHECK(selectThreadsLanes({}, row.name).value() == expected);
        CHECK(selectThreadsLanes(Flags { flag }, std::nullopt).value() == expected);
        CHECK(selectThreadsLanes(Flags { flag }, "").value() == expected);
        CHECK(selectThreadsLanes(Flags { flag }, row.name).value() == expected);
    }
}

TEST_CASE("FuzzRowOptions.threadsLaneRefusals")
{
    // The flags, ISOLINE_FUZZ_LANE, and what the refusal names.
    struct Refusal
    {
        std::vector<std::string_view> flags;
        std::optional<std::string_view> environment;
        std::string_view named;
    };
    for (auto const& row: std::to_array<Refusal>({
             { .flags = {}, .environment = "production", .named = "ISOLINE_FUZZ_LANE" },
             { .flags = { "-isoline_lane=production" },
               .environment = std::nullopt,
               .named = "'production'" },
             { .flags = { "-isoline_lane=" }, .environment = std::nullopt, .named = "-isoline_lane" },
             { .flags = { "-isoline_lane" }, .environment = std::nullopt, .named = "-isoline_lane" },
             { .flags = { "-isoline_participants=every" },
               .environment = std::nullopt,
               .named = "-isoline_participants" },
             { .flags = { "-isoline_lane=t1", "-isoline_lane=t1" },
               .environment = std::nullopt,
               .named = "twice" },
             { .flags = { "-isoline_lane=t1" }, .environment = "t2", .named = "different lanes" },
         }))
    {
        CAPTURE(row.flags, row.named);
        auto const lanes = isoline::fuzz::selectThreadsLanes(row.flags, row.environment);
        REQUIRE_FALSE(lanes.has_value());
        CHECK(lanes.error().contains(row.named));
    }
}
