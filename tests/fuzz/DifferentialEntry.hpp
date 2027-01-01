// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "FuzzTargets.hpp"
#include <isoline/execution/FaultHandler.hpp>

namespace isoline::fuzz
{

/// What sets one differential target apart from the others: the rest is DifferentialEntry's.
struct DifferentialTarget
{
    std::string_view name;                   ///< Its executable, which its messages start with.
    EngineSet engines = EngineSet::Explicit; ///< The engines it compares when no row narrows them.
    DifferentialForm form = DifferentialForm::LoneModule; ///< What its inputs generate.
    std::string_view triage; ///< What to do with the input of a finding, as the last line of its report.
};

/// The entry points of a differential target (FuzzerEntry), configured once by the environment and a
/// fuzz-table row's flags: ISOLINE_FUZZ_LANE names the one lane it runs (which -isoline_lane= must then agree
/// with), and ISOLINE_FUZZ_LAST_INPUT a file each input is written to before it runs.
class DifferentialEntry
{
  public:
    /// Reads the environment and @p rowFlags for @p target. Exits the process with ExitSkipped where @p
    /// target compares guard-page code and this host's backend withholds it.
    /// @param target The target.
    /// @param rowFlags The command line's row flags (splitRowFlags()).
    /// @return The entry, or why it cannot run: a flag it does not know, two lanes, or a participant this
    /// build
    ///         or host cannot run.
    [[nodiscard]] static std::expected<DifferentialEntry, std::string> create(
        DifferentialTarget const& target, std::span<std::string_view const> rowFlags);

    /// Runs one input (runDifferential()).
    /// @param input The fuzzer's bytes.
    /// @return Nothing, or the divergence, as the lines to print.
    [[nodiscard]] std::expected<void, std::string> run(std::span<std::byte const> input) const;

  private:
    DifferentialEntry(DifferentialTarget const& target,
                      DifferentialSelection selection,
                      std::optional<std::filesystem::path> lastInputPath,
                      std::shared_ptr<execution::FaultHandler> faultHandler);

    DifferentialTarget _target;
    DifferentialSelection _selection;
    std::optional<std::filesystem::path> _lastInputPath;
    std::shared_ptr<execution::FaultHandler> _faultHandler; ///< Held for guard-page code; null without it.
};

} // namespace isoline::fuzz
