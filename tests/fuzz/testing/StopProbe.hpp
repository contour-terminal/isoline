// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

// Asks a running tool to stop as a terminal's Ctrl+C does, and measures how long it takes: what the fuzz
// tools' stop test holds each tool to. One source file per platform, chosen by CMake.
namespace isoline::fuzz::testing
{

/// How a process is asked to stop.
enum class StopRequest : uint8_t
{
    Interrupt, ///< SIGINT, as a terminal's Ctrl+C sends it.
    Terminate, ///< SIGTERM, as kill(1) sends it.
};

/// How a process asked to stop ended.
enum class StopEnd : uint8_t
{
    Exited,       ///< It exited, with StopResult::status as its exit status.
    Signalled,    ///< A signal ended it, StopResult::status.
    StillRunning, ///< It was still running at the deadline, and was killed.
};

/// How a process asked to stop ended, and when.
struct StopResult
{
    StopEnd end = StopEnd::Exited; ///< How it ended.
    int status = 0;                ///< Its exit status, or the signal that ended it.
    /// From the stop request to its end, to the microsecond (a tool may stop within a millisecond); none
    /// where it ended before the request.
    std::optional<std::chrono::microseconds> afterRequest;
    std::string output; ///< Everything it wrote, standard output and error interleaved.
};

/// Why a process could not be asked to stop.
enum class StopProbeErrorKind : uint8_t
{
    NotStarted,  ///< It could not be started.
    Unsupported, ///< This platform's probe cannot ask a child to stop.
};

/// Why a process could not be asked to stop, and what the system said.
struct StopProbeError
{
    StopProbeErrorKind kind = StopProbeErrorKind::NotStarted; ///< Why.
    std::string detail;                                       ///< The program, and the system's words.
};

/// Starts @p program, waits @p delay, asks it to stop by @p request, and waits for its end, at most
/// @p deadline after the request: past it, the program is killed.
/// @param program The executable.
/// @param arguments Its arguments, each passed as it is.
/// @param outputFile Where its standard output and error go; overwritten.
/// @param request How it is asked to stop.
/// @param delay How long it runs before the request.
/// @param deadline How long it may take to stop.
/// @return How it ended, or why it could not be asked.
[[nodiscard]] std::expected<StopResult, StopProbeError> stopAfter(std::filesystem::path const& program,
                                                                  std::span<std::string const> arguments,
                                                                  std::filesystem::path const& outputFile,
                                                                  StopRequest request,
                                                                  std::chrono::milliseconds delay,
                                                                  std::chrono::milliseconds deadline);

/// Makes @p path an input that blocks whoever reads it until something writes it: a named pipe.
/// @param path Where; nothing may be there.
/// @return Nothing, or why it cannot be made.
[[nodiscard]] std::expected<void, StopProbeError> makeBlockingInput(std::filesystem::path const& path);

} // namespace isoline::fuzz::testing
