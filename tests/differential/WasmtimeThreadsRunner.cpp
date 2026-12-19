// SPDX-License-Identifier: Apache-2.0
#include "WasmtimeThreadsRunner.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "TrapMapping.hpp"

namespace isoline::differential
{

namespace
{

    /// The words of @p line, split at spaces; the last one takes the rest of the line when @p maxWords is
    /// reached.
    [[nodiscard]] std::vector<std::string_view> wordsOf(std::string_view line, std::size_t maxWords)
    {
        auto words = std::vector<std::string_view> {};
        while (!line.empty() && words.size() + 1 < maxWords)
        {
            auto const space = line.find(' ');
            words.push_back(line.substr(0, space));
            line = space == std::string_view::npos ? std::string_view {} : line.substr(space + 1);
        }
        if (!line.empty())
            words.push_back(line);
        return words;
    }

    [[nodiscard]] std::optional<uint64_t> numberOf(std::string_view word)
    {
        auto value = uint64_t { 0 };
        auto const [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
        if (error != std::errc {} || end != word.data() + word.size())
            return std::nullopt;
        return value;
    }

} // namespace

FieldMask wasmtimeThreadsFields() noexcept
{
    auto mask = FieldMask {};
    for (auto const& row: ThreadsFields)
        if (row.dependence == ScheduleDependence::Independent && row.field != ThreadsField::Failure)
            mask = mask.with(row.field);
    return mask;
}

ThreadsObservation ThreadsRunnerAnswer::reconciledWith(ThreadsObservation const& expected) const
{
    auto reconciled = observation;
    auto const agents = std::min({ reconciled.agents.size(), agreeingTraps.size(), expected.agents.size() });
    for (auto const index: std::views::iota(std::size_t { 0 }, agents))
    {
        auto const& codes = agreeingTraps[index];
        auto const& expectedTrap = expected.agents[index].trap;
        if (expectedTrap && std::ranges::find(codes, *expectedTrap) != codes.end())
            reconciled.agents[index].trap = expectedTrap;
    }
    return reconciled;
}

std::expected<ThreadsRunnerAnswer, std::string> parseThreadsRunnerOutput(std::string_view output,
                                                                         uint32_t agents)
{
    auto answer = ThreadsRunnerAnswer {};
    auto& observation = answer.observation;
    observation.agents.resize(agents);
    answer.agreeingTraps.resize(agents);
    auto seenAgents = uint32_t { 0 };
    auto seenMemory = false;
    for (auto const lineRange: std::views::split(output, '\n'))
    {
        auto line = std::string_view { lineRange.begin(), lineRange.end() };
        // A runner on Windows writes its standard output in text mode, each line ending in "\r\n".
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        if (line.empty())
            continue;
        auto const words = wordsOf(line, 4);
        if (words.size() == 2 && words[0] == "time")
        {
            auto const nanoseconds = numberOf(words[1]);
            if (!nanoseconds)
                return std::unexpected { std::format("unparsed time line: {}", line) };
            answer.wallClock = std::chrono::nanoseconds { *nanoseconds };
            continue;
        }
        if (words.size() == 3 && words[0] == "memory")
        {
            auto const pages = numberOf(words[1]);
            auto const digest = numberOf(words[2]);
            if (!pages || !digest)
                return std::unexpected { std::format("unparsed memory line: {}", line) };
            observation.memoryPages = *pages;
            observation.memoryDigest = *digest;
            seenMemory = true;
            continue;
        }
        auto const index = words.size() >= 3 && words[0] == "agent" ? numberOf(words[1]) : std::nullopt;
        if (!index || *index != seenAgents || *index >= agents)
            return std::unexpected { std::format("unexpected line: {}", line) };
        auto& agent = observation.agents[*index];
        if (words[2] == "trap" && words.size() == 4)
        {
            auto const* const mapping = trapMappingOf(words[3]);
            if (mapping == nullptr)
                return std::unexpected { std::format("unmapped trap: {}", words[3]) };
            agent.trap = mapping->agreeing().front();
            answer.agreeingTraps[*index] = mapping->agreeing();
        }
        else if (words[2] == "ok" && words.size() == 4)
        {
            auto const results = wordsOf(words[3], AgentResultCount + 1);
            if (results.size() != AgentResultCount)
                return std::unexpected { std::format("expected {} results: {}", AgentResultCount, line) };
            for (auto const result: std::views::iota(std::size_t { 0 }, AgentResultCount))
            {
                auto const value = numberOf(results[result]);
                if (!value)
                    return std::unexpected { std::format("unparsed result: {}", line) };
                agent.results[result] = *value;
            }
        }
        else
            return std::unexpected { std::format("unexpected line: {}", line) };
        ++seenAgents;
    }
    if (seenAgents != agents || !seenMemory)
        return std::unexpected { std::format(
            "{} of {} agents and {} memory line", seenAgents, agents, seenMemory ? 1 : 0) };
    return answer;
}

WasmtimeThreadsRunner::WasmtimeThreadsRunner(std::filesystem::path runner,
                                             IProcessRunner& processes,
                                             IModuleFiles& files,
                                             std::chrono::milliseconds deadline,
                                             std::chrono::milliseconds grace):
    _runner { std::move(runner) },
    _processes { &processes },
    _files { &files },
    _deadline { deadline },
    _grace { grace }
{
}

std::expected<ThreadsRunnerAnswer, ThreadsRunnerError> WasmtimeThreadsRunner::run(
    ThreadsProgram const& program, uint64_t seed) const
{
    auto const killDeadline = _deadline + _grace;
    auto answer = attempt(program, seed, killDeadline);
    if (answer
        || ThreadsRunnerErrorRows[std::to_underlying(answer.error().kind)].recovery != OracleRecovery::Rerun)
        return answer;
    _reruns.fetch_add(1, std::memory_order_relaxed);
    auto const longer = killDeadline * OracleRerunDeadlineScale;
    return attempt(program, seed, longer).transform_error([longer](ThreadsRunnerError error) {
        error.detail = std::format("rerun with a CPU budget of {}: {}", longer, error.detail);
        return error;
    });
}

std::expected<ThreadsRunnerAnswer, ThreadsRunnerError> WasmtimeThreadsRunner::attempt(
    ThreadsProgram const& program, uint64_t seed, std::chrono::milliseconds killDeadline) const
{
    auto const path = _files->write(program.bytes);
    if (!path)
        return std::unexpected { ThreadsRunnerError { .kind = ThreadsRunnerErrorKind::ModuleFile,
                                                      .detail = path.error() } };
    auto const arguments = std::to_array<std::string>({ path->string(),
                                                        std::to_string(program.agents),
                                                        std::to_string(seed),
                                                        std::to_string(_deadline.count()) });
    auto const ended = _processes->run(_runner, arguments, killDeadline);
    if (!ended)
        return std::unexpected { ThreadsRunnerError {
            .kind = ended.error().kind == ProcessErrorKind::TimedOut ? ThreadsRunnerErrorKind::Overran
                                                                     : ThreadsRunnerErrorKind::Process,
            .detail = std::format("the runner gave no result: {}", ended.error().detail) } };
    if (ended->exitCode == ThreadsRunnerDeadlineExit)
        return std::unexpected { ThreadsRunnerError { .kind = ThreadsRunnerErrorKind::Deadline,
                                                      .detail = ended->standardError } };
    if (ended->exitCode != 0)
        return std::unexpected { ThreadsRunnerError {
            .kind = ThreadsRunnerErrorKind::Failed,
            .detail = std::format("the runner exited with {}: {}", ended->exitCode, ended->standardError) } };
    return parseThreadsRunnerOutput(ended->standardOutput, program.agents)
        .transform_error([](std::string detail) {
            return ThreadsRunnerError { .kind = ThreadsRunnerErrorKind::Unparsed,
                                        .detail = std::move(detail) };
        });
}

} // namespace isoline::differential
