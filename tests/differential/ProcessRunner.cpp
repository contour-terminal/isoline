// SPDX-License-Identifier: Apache-2.0
#include "ProcessRunner.hpp"

#include <core/platform/NativeFileSystem.hpp>

#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <utility>

namespace isoline::differential
{

ProcessRunner::ProcessRunner(std::filesystem::path scratchDirectory):
    ProcessRunner { std::move(scratchDirectory),
                    ProcessClocks { .cpu = systemChildCpuClock(), .wall = core::defaultSteadyClock() } }
{
}

ProcessRunner::ProcessRunner(std::filesystem::path scratchDirectory, ProcessClocks clocks):
    _scratchDirectory { std::move(scratchDirectory) }, _cpuClock { &clocks.cpu }, _wallClock { &clocks.wall }
{
}

std::expected<ProcessResult, ProcessError> readOutputs(std::filesystem::path const& outputPath,
                                                       std::filesystem::path const& errorPath,
                                                       int exitCode)
{
    auto standardOutput = core::platform::NativeFileSystem::instance().readFile(outputPath);
    auto standardError = core::platform::NativeFileSystem::instance().readFile(errorPath);
    removeOutputs(outputPath, errorPath);
    if (!standardOutput)
        return std::unexpected { ProcessError { .kind = ProcessErrorKind::Output,
                                                .detail = standardOutput.error() } };
    if (!standardError)
        return std::unexpected { ProcessError { .kind = ProcessErrorKind::Output,
                                                .detail = standardError.error() } };
    return ProcessResult { .exitCode = exitCode,
                           .standardOutput = std::move(*standardOutput),
                           .standardError = std::move(*standardError) };
}

void removeOutputs(std::filesystem::path const& outputPath, std::filesystem::path const& errorPath) noexcept
{
    auto ignored = std::error_code {};
    std::filesystem::remove(outputPath, ignored);
    std::filesystem::remove(errorPath, ignored);
}

} // namespace isoline::differential
