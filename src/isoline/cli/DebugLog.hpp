// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/cli/Verbs.hpp>

namespace isoline::cli
{

/// The file `isoline debug --log` names. What it holds is replaced only once a launch is known not to read
/// it, as the command line names the log before a client names its program.
class DebugLog
{
  public:
    /// Opens the log and changes nothing in it, so that one nobody can write to is told before a session.
    /// @param context The verb's; what it names outlives the log.
    /// @param path The file.
    /// @return The log; or why there is none.
    [[nodiscard]] static std::expected<DebugLog, Failure> open(VerbContext const& context, std::string path);

    /// Writes that a session has begun: a server that is killed leaves that.
    /// @param readFiles What the launch reads.
    /// @param writtenFiles What it writes.
    /// @return Nothing; or that the log is one of them, by whatever path, which it then never writes to.
    [[nodiscard]] std::expected<void, Failure> begin(std::span<std::string const> readFiles,
                                                     std::span<std::string const> writtenFiles);

    /// Writes how the session ended.
    /// @param text The line.
    /// @return Nothing; or why it is not written.
    [[nodiscard]] std::expected<void, Failure> conclude(std::string_view text);

  private:
    DebugLog(VerbContext const& context, std::string path): _context { context }, _path { std::move(path) } {}

    VerbContext _context;
    std::string _path;
    std::optional<Failure> _refusal {}; ///< Why it must not be written to; none: it may.
};

} // namespace isoline::cli
