// SPDX-License-Identifier: Apache-2.0
// ProcessRunner::run() on Windows: CreateProcessW, standard input from NUL, each output to a file, and the
// process judged by its CPU time (GetProcessTimes) and the wall time (KillRule), terminated once its rule
// says.
#include <bit>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <windows.h>

#include "ProcessRunner.hpp"

namespace isoline::differential
{

namespace
{
    /// The first NTSTATUS error status (severity "error"): a process that ends with one ended abnormally,
    /// by an unhandled exception or a fail-fast.
    constexpr auto ErrorStatusBase = DWORD { 0xC000'0000 };
    /// The status the runner ends a process with once its rule says.
    constexpr auto KilledStatus = UINT { 0xC000'013A };
    /// How long the runner waits for a process between two looks at its clocks.
    constexpr auto LookEvery = DWORD { 10 };
    /// The FILETIME unit: 100 ns.
    constexpr auto NanosecondsPerFileTimeUnit = uint64_t { 100 };

    /// @p time, a count of 100 ns units in two halves, as one number.
    [[nodiscard]] constexpr uint64_t unitsOf(FILETIME const& time) noexcept
    {
        return (uint64_t { time.dwHighDateTime } << 32U) | time.dwLowDateTime;
    }

    /// The system's accounting of a process's CPU time: GetProcessTimes() of its handle, kernel and user.
    class SystemChildCpuClock final: public IChildCpuClock
    {
      public:
        [[nodiscard]] std::optional<std::chrono::nanoseconds> cpuTimeOf(
            ChildProcess child) const noexcept override
        {
            auto creation = FILETIME {};
            auto exit = FILETIME {};
            auto kernel = FILETIME {};
            auto user = FILETIME {};
            if (GetProcessTimes(std::bit_cast<HANDLE>(child.native), &creation, &exit, &kernel, &user) == 0)
                return std::nullopt;
            return std::chrono::nanoseconds { static_cast<std::chrono::nanoseconds::rep>(
                (unitsOf(kernel) + unitsOf(user)) * NanosecondsPerFileTimeUnit) };
        }
    };

    /// A handle, closed with its scope.
    class Handle
    {
      public:
        explicit Handle(HANDLE handle) noexcept: _handle { handle } {}
        ~Handle()
        {
            if (isOpen())
                CloseHandle(_handle);
        }
        Handle(Handle const&) = delete;
        Handle(Handle&&) = delete;
        Handle& operator=(Handle const&) = delete;
        Handle& operator=(Handle&&) = delete;

        [[nodiscard]] HANDLE get() const noexcept { return _handle; }
        [[nodiscard]] bool isOpen() const noexcept
        {
            return _handle != nullptr && _handle != INVALID_HANDLE_VALUE;
        }

      private:
        HANDLE _handle;
    };

    /// @p text, UTF-8, as UTF-16.
    [[nodiscard]] std::wstring wide(std::string_view text)
    {
        return std::filesystem::path {
            std::u8string_view { reinterpret_cast<char8_t const*>(text.data()), text.size() }
        }.wstring();
    }

    /// Appends @p argument to @p commandLine quoted as CommandLineToArgvW and the C runtime split it: in
    /// quotes when it is empty or holds a space, a tab or a quote, each quote escaped, and the backslashes
    /// before a quote (or the closing one) doubled.
    void appendQuoted(std::wstring& commandLine, std::wstring_view argument)
    {
        if (!commandLine.empty())
            commandLine += L' ';
        if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
        {
            commandLine += argument;
            return;
        }
        commandLine += L'"';
        auto backslashes = std::size_t { 0 };
        for (auto const character: argument)
        {
            if (character == L'\\')
            {
                ++backslashes;
                continue;
            }
            if (character == L'"')
                commandLine.append((2 * backslashes) + 1, L'\\');
            else
                commandLine.append(backslashes, L'\\');
            backslashes = 0;
            commandLine += character;
        }
        commandLine.append(2 * backslashes, L'\\');
        commandLine += L'"';
    }

    /// A file the child inherits as one of its standard handles.
    [[nodiscard]] HANDLE inheritable(std::filesystem::path const& path, DWORD access, DWORD disposition)
    {
        auto attributes = SECURITY_ATTRIBUTES { .nLength = sizeof(SECURITY_ATTRIBUTES),
                                                .lpSecurityDescriptor = nullptr,
                                                .bInheritHandle = TRUE };
        return CreateFileW(path.c_str(),
                           access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           &attributes,
                           disposition,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    }
    /// Starts @p program with its standard handles, and waits for it to end, terminating it once @p rule
    /// says, judged against its CPU time and the wall time since @p started.
    /// @return Its exit status, or why it gave no result.
    [[nodiscard]] std::expected<DWORD, ProcessError> runToItsEnd(std::filesystem::path const& program,
                                                                 std::span<std::string const> arguments,
                                                                 KillRule const& rule,
                                                                 ProcessClocks clocks,
                                                                 core::SteadyTimePoint started,
                                                                 Handle const& input,
                                                                 Handle const& output,
                                                                 Handle const& error)
    {
        auto commandLine = std::wstring {};
        appendQuoted(commandLine, program.wstring());
        for (auto const& argument: arguments)
            appendQuoted(commandLine, wide(argument));
        auto startup = STARTUPINFOW {};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = input.get();
        startup.hStdOutput = output.get();
        startup.hStdError = error.get();
        auto process = PROCESS_INFORMATION {};
        if (CreateProcessW(program.c_str(),
                           commandLine.data(),
                           nullptr,
                           nullptr,
                           TRUE,
                           0,
                           nullptr,
                           nullptr,
                           &startup,
                           &process)
            == 0)
            return std::unexpected { ProcessError {
                .kind = ProcessErrorKind::NotStarted,
                .detail = std::format("cannot run {}: error {}", program.string(), GetLastError()) } };
        auto const processHandle = Handle { process.hProcess };
        auto const threadHandle = Handle { process.hThread };
        auto const child = ChildProcess { .native = std::bit_cast<std::intptr_t>(processHandle.get()) };
        auto childJudge = ChildJudge { rule };
        while (WaitForSingleObject(processHandle.get(), LookEvery) == WAIT_TIMEOUT)
        {
            auto const verdict = childJudge.look(
                clocks.cpu.cpuTimeOf(child),
                std::chrono::duration_cast<std::chrono::nanoseconds>(clocks.wall.now() - started));
            if (verdict == KillVerdict::KeepRunning)
                continue;
            // A process that ended since the wait above is reported by its exit status, not as killed.
            if (WaitForSingleObject(processHandle.get(), 0) == WAIT_OBJECT_0)
                break;
            TerminateProcess(processHandle.get(), KilledStatus);
            WaitForSingleObject(processHandle.get(), INFINITE);
            return std::unexpected { ProcessError { .kind = ProcessErrorKind::TimedOut,
                                                    .detail = killDetail(program, verdict, childJudge) } };
        }
        auto exitCode = DWORD { 0 };
        GetExitCodeProcess(processHandle.get(), &exitCode);
        return exitCode;
    }
} // namespace

IChildCpuClock const& systemChildCpuClock() noexcept
{
    static auto const clock = SystemChildCpuClock {};
    return clock;
}

ChildProcess thisProcess() noexcept
{
    return ChildProcess { .native = std::bit_cast<std::intptr_t>(GetCurrentProcess()) };
}

std::expected<ProcessResult, ProcessError> ProcessRunner::run(std::filesystem::path const& program,
                                                              std::span<std::string const> arguments,
                                                              std::chrono::milliseconds timeout)
{
    auto const started = _wallClock->now();
    auto const stem = _scratchDirectory / std::format("process-{}-{}", GetCurrentProcessId(), _runs++);
    auto const outputPath = std::filesystem::path { stem.wstring() + L".out" };
    auto const errorPath = std::filesystem::path { stem.wstring() + L".err" };
    auto exitCode = DWORD { 0 };
    // Set when the process gave no result; the output files are removed once their handles are closed,
    // since Windows deletes no file that is open.
    auto failure = std::optional<ProcessError> {};
    {
        auto const input = Handle { inheritable(L"NUL", GENERIC_READ, OPEN_EXISTING) };
        auto const output = Handle { inheritable(outputPath, GENERIC_WRITE, CREATE_ALWAYS) };
        auto const error = Handle { inheritable(errorPath, GENERIC_WRITE, CREATE_ALWAYS) };
        if (!input.isOpen() || !output.isOpen() || !error.isOpen())
            failure = ProcessError { .kind = ProcessErrorKind::NotStarted,
                                     .detail = std::format("cannot open the files of {}", program.string()) };

        if (!failure)
        {
            if (auto const ran = runToItsEnd(program,
                                             arguments,
                                             killRuleFor(timeout, _killPolicy),
                                             ProcessClocks { .cpu = *_cpuClock, .wall = *_wallClock },
                                             started,
                                             input,
                                             output,
                                             error))
                exitCode = *ran;
            else
                failure = ran.error();
        }
    }
    if (failure)
    {
        removeOutputs(outputPath, errorPath);
        return std::unexpected { std::move(*failure) };
    }
    if (exitCode >= ErrorStatusBase)
    {
        removeOutputs(outputPath, errorPath);
        return std::unexpected { ProcessError {
            .kind = ProcessErrorKind::Killed,
            .detail = std::format("{} ended with status {:#010x}", program.string(), exitCode) } };
    }
    return readOutputs(outputPath, errorPath, static_cast<int>(exitCode));
}

} // namespace isoline::differential
