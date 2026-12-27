// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/DebugLog.hpp>

#include <core/net/EventLoop.hpp>

#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/cli/DebugStreams.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>

namespace isoline::cli
{

std::expected<DebugLog, Failure> DebugLog::open(VerbContext const& context, std::string path)
{
    if (path == StandardStreamPath)
        return fail(Refusal::CommandLine,
                    "isoline debug: error: standard output is the client's; name a file (--log)");
    auto const& environment = context.environment;
    if (auto const file =
            environment.loop->blockOn(openOutputFile(&environment.fileSystem, path, OldContents::Kept));
        !file)
        return fail(Refusal::Unwritable, std::format("isoline debug: error: {} (--log)", file.error()));
    return DebugLog { context, std::move(path) };
}

std::expected<void, Failure> DebugLog::begin(std::span<std::string const> readFiles,
                                             std::span<std::string const> writtenFiles)
{
    for (auto const& input: readFiles)
        if (auto checked = checkOutput(_context, input, _path, OutputContent::Text); !checked)
        {
            _refusal = checked.error();
            return checked;
        }
    for (auto const& output: writtenFiles)
        if (_context.files.isSameFile(output, _path))
        {
            _refusal =
                Failure { .refusal = Refusal::CommandLine,
                          .message = std::format("{}: error: the launch writes to this file, which is the "
                                                 "server's log (--log)",
                                                 output) };
            return std::unexpected { *_refusal };
        }
    return conclude("isoline debug: the session has begun");
}

std::expected<void, Failure> DebugLog::conclude(std::string_view text)
{
    if (_refusal.has_value())
        return std::unexpected { *_refusal };
    auto const line = std::format("{}\n", text);
    return writeOutput(_context, _path, std::as_bytes(std::span { line }));
}

} // namespace isoline::cli
