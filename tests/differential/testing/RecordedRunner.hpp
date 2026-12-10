// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ProcessRunner.hpp"
#include "WasmtimeOracle.hpp"

/// Test doubles of the oracle's seams: a process runner that replays recorded runs, and module files that
/// are never written.
namespace isoline::differential::testing
{

/// Replays recorded runs of Wasmtime, in order, the last for every run past them, and keeps the arguments of
/// the last run and the deadline of each.
class RecordedRunner final: public IProcessRunner
{
  public:
    /// A runner answering every run with @p recorded.
    /// @param recorded The run's result, or its error.
    explicit RecordedRunner(std::expected<ProcessResult, ProcessError> recorded):
        _recorded { std::move(recorded) }
    {
    }

    /// A runner answering its runs with @p recorded in order, and every run past them with the last.
    /// @param recorded Each run's result, or its error: at least one.
    explicit RecordedRunner(std::vector<std::expected<ProcessResult, ProcessError>> recorded):
        _recorded { std::move(recorded) }
    {
    }

    /// @copydoc IProcessRunner::run
    [[nodiscard]] std::expected<ProcessResult, ProcessError> run(std::filesystem::path const& program,
                                                                 std::span<std::string const> arguments,
                                                                 std::chrono::milliseconds timeout) override
    {
        _program = program;
        _arguments.assign(arguments.begin(), arguments.end());
        _timeouts.push_back(timeout);
        return _recorded[std::min(_timeouts.size(), _recorded.size()) - 1];
    }

    /// The program of the last run.
    [[nodiscard]] std::filesystem::path const& program() const noexcept { return _program; }
    /// The arguments of the last run.
    [[nodiscard]] std::vector<std::string> const& arguments() const noexcept { return _arguments; }
    /// The deadline of the last run.
    [[nodiscard]] std::chrono::milliseconds timeout() const noexcept
    {
        return _timeouts.empty() ? std::chrono::milliseconds {} : _timeouts.back();
    }
    /// The deadline of every run, in order.
    [[nodiscard]] std::vector<std::chrono::milliseconds> const& timeouts() const noexcept
    {
        return _timeouts;
    }

  private:
    std::vector<std::expected<ProcessResult, ProcessError>> _recorded;
    std::vector<std::chrono::milliseconds> _timeouts;
    std::filesystem::path _program;
    std::vector<std::string> _arguments;
};

/// Module files that are never written: each module is named /modules/module.wasm.
class NamedModuleFiles final: public IModuleFiles
{
  public:
    /// @copydoc IModuleFiles::write
    [[nodiscard]] std::expected<std::filesystem::path, std::string> write(
        std::span<std::byte const> /*module*/) override
    {
        return std::filesystem::path { "/modules/module.wasm" };
    }
};

} // namespace isoline::differential::testing
