// SPDX-License-Identifier: Apache-2.0
// stopAfter() on Windows: unsupported. Windows has no libFuzzer build; the replay main and the writers keep
// the default console control handler, which ends the process. A test cannot send a child Ctrl+C
// (CTRL_C_EVENT reaches every process of the console, the test's own and CTest's), and CTRL_BREAK_EVENT needs
// a console the child shares, which a CI runner's test does not have.
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string>

#include "StopProbe.hpp"

namespace isoline::fuzz::testing
{

std::expected<StopResult, StopProbeError> stopAfter(std::filesystem::path const& program,
                                                    std::span<std::string const> /*arguments*/,
                                                    std::filesystem::path const& /*outputFile*/,
                                                    StopRequest /*request*/,
                                                    std::chrono::milliseconds /*delay*/,
                                                    std::chrono::milliseconds /*deadline*/)
{
    return std::unexpected { StopProbeError {
        .kind = StopProbeErrorKind::Unsupported,
        .detail = std::format("{}: a test cannot send a child Ctrl+C on Windows (StopProbeWindows.cpp)",
                              program.string()) } };
}

std::expected<void, StopProbeError> makeBlockingInput(std::filesystem::path const& path)
{
    return std::unexpected { StopProbeError {
        .kind = StopProbeErrorKind::Unsupported,
        .detail =
            std::format("{}: no named pipe for a test on Windows (StopProbeWindows.cpp)", path.string()) } };
}

} // namespace isoline::fuzz::testing
