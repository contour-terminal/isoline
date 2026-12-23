// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ScriptRunner.hpp"
#include "SpecCheck.hpp"
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::spectest
{

/// Whether a script's agents race, which decides what two runs of it must have in common.
enum class Agents : uint8_t
{
    One, ///< It starts no thread: everything.
    /// It starts threads. What a call returns, how many steps it takes (a thread may loop until another
    /// wrote) and what a shared memory holds may then depend on how they interleave, within what the script's
    /// assertions allow (its litmus tests are made of that): these are left to the assertions, whose verdicts
    /// every run has. All else is compared.
    Several,
};

/// What a run of a script did, as far as a guest or its host can tell: per agent, each call's results or
/// failure with the steps it took, and what the agent's memories, tables and globals hold at its end. Two
/// runs of one script that a debugger must not tell apart have equal ones (firstDifference()).
class OutcomeLog final: public IAgentObserver
{
  public:
    /// @param agents Whether the script starts threads.
    explicit OutcomeLog(Agents agents) noexcept: _agents { agents } {}

    void acted(std::optional<std::size_t> thread,
               runtime::Store const& store,
               std::expected<std::span<runtime::Value const>, Failure> const& outcome) override;
    void agentFinished(std::optional<std::size_t> thread, runtime::Store const& store) override;

    /// How many lines it has, over every agent, once all ended.
    [[nodiscard]] std::size_t size() const;

    /// The first line in which another run did not do as this one.
    /// @param other The other run's, its agents ended.
    /// @return Both lines, as text; nothing where the logs are equal.
    [[nodiscard]] std::optional<std::string> firstDifference(OutcomeLog const& other) const;

  private:
    /// Adds @p line to @p thread's.
    void add(std::optional<std::size_t> thread, std::string line);

    Agents _agents;
    mutable std::mutex _mutex;
    /// Each agent's lines, by the ordinal of its Thread command.
    std::map<std::optional<std::size_t>, std::vector<std::string>> _lines;
};

} // namespace isoline::spectest
