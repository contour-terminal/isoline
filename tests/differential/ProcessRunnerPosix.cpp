// SPDX-License-Identifier: Apache-2.0
// ProcessRunner::run() on POSIX systems: fork and execv, standard input from /dev/null, each output to a
// file, a pipe that reports a failed exec, and the child judged by its CPU time and the wall time (KillRule).
// The system's reader of a process's CPU time is here too, one branch per system: this file is the POSIX
// row of tests/differential/CMakeLists.txt's ProcessRunner sources.
#include <sys/wait.h>

#ifdef __APPLE__
    #include <libproc.h>

    #include <mach/mach_time.h>
#elifdef __FreeBSD__
    #include <sys/sysctl.h>
    #include <sys/types.h>
    #include <sys/user.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include "ProcessRunner.hpp"

namespace isoline::differential
{

namespace
{
    /// The status a child that could not execute its program exits with, as a shell's does.
    constexpr auto CannotExecute = 127;
    /// How long the runner sleeps between two looks at the child: from the first to the longest, doubling.
    constexpr auto FirstWait = std::chrono::microseconds { 100 };
    constexpr auto LongestWait = std::chrono::milliseconds { 10 };

    /// A file descriptor, closed with its scope.
    class Descriptor
    {
      public:
        explicit Descriptor(int descriptor) noexcept: _descriptor { descriptor } {}
        ~Descriptor() { close(); }
        Descriptor(Descriptor const&) = delete;
        Descriptor(Descriptor&&) = delete;
        Descriptor& operator=(Descriptor const&) = delete;
        Descriptor& operator=(Descriptor&&) = delete;

        [[nodiscard]] int get() const noexcept { return _descriptor; }

        /// Closes it now, before its scope ends.
        void close() noexcept
        {
            if (_descriptor >= 0)
                ::close(_descriptor);
            _descriptor = -1;
        }

      private:
        int _descriptor;
    };

    [[nodiscard]] std::string systemError(int error)
    {
        return std::generic_category().message(error);
    }

#ifdef __APPLE__
    /// @param process A process this one may inspect: its own, or a child.
    /// @return Its user and system time, from proc_pid_rusage(); nullopt where it cannot be read.
    [[nodiscard]] std::optional<std::chrono::nanoseconds> processCpuTime(pid_t process) noexcept
    {
        auto info = rusage_info_v2 {};
        if (::proc_pid_rusage(process, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t*>(&info)) != 0)
            return std::nullopt;
        // In Mach absolute time units, which are not nanoseconds on Apple silicon: the timebase converts
        // them.
        auto timebase = mach_timebase_info_data_t {};
        if (::mach_timebase_info(&timebase) != KERN_SUCCESS || timebase.denom == 0)
            return std::nullopt;
        auto const units = info.ri_user_time + info.ri_system_time;
        return std::chrono::nanoseconds { static_cast<std::chrono::nanoseconds::rep>(units * timebase.numer
                                                                                     / timebase.denom) };
    }
#elifdef __linux__
    /// The fields of /proc/<pid>/stat between the command's closing parenthesis and utime (field 14): state
    /// (3) through cmajflt (13).
    constexpr auto FieldsBeforeUserTime = 11;

    /// @param process A process this one may inspect: its own, or a child.
    /// @return Its user and system time, from /proc/<pid>/stat; nullopt where it cannot be read.
    [[nodiscard]] std::optional<std::chrono::nanoseconds> processCpuTime(pid_t process) noexcept
    {
        try
        {
            auto file = std::ifstream { std::format("/proc/{}/stat", process) };
            auto line = std::string {};
            if (!std::getline(file, line))
                return std::nullopt;
            // The command may hold spaces and parentheses itself: the fields start after its last ')'.
            auto const close = line.rfind(')');
            if (close == std::string::npos)
                return std::nullopt;
            auto fields = std::istringstream { line.substr(close + 1) };
            auto skipped = std::string {};
            for ([[maybe_unused]] auto const field: std::views::iota(0, FieldsBeforeUserTime))
                fields >> skipped;
            auto userTicks = uint64_t { 0 };
            auto systemTicks = uint64_t { 0 };
            if (!(fields >> userTicks >> systemTicks))
                return std::nullopt;
            auto const ticksPerSecond = ::sysconf(_SC_CLK_TCK);
            if (ticksPerSecond <= 0)
                return std::nullopt;
            auto const nanosecondsPerTick = std::nano::den / static_cast<uint64_t>(ticksPerSecond);
            return std::chrono::nanoseconds { static_cast<std::chrono::nanoseconds::rep>(
                (userTicks + systemTicks) * nanosecondsPerTick) };
        }
        catch (...)
        {
            return std::nullopt;
        }
    }
#elifdef __FreeBSD__
    /// @param process A process this one may inspect: its own, or a child.
    /// @return The run time of all its threads, from the kern.proc.pid sysctl; nullopt where it cannot be
    /// read.
    [[nodiscard]] std::optional<std::chrono::nanoseconds> processCpuTime(pid_t process) noexcept
    {
        auto request = std::array<int, 4> { CTL_KERN, KERN_PROC, KERN_PROC_PID, process };
        auto info = kinfo_proc {};
        auto size = sizeof(info);
        if (::sysctl(request.data(), static_cast<u_int>(request.size()), &info, &size, nullptr, 0) != 0
            || size != sizeof(info))
            return std::nullopt;
        return std::chrono::microseconds { static_cast<std::chrono::microseconds::rep>(info.ki_runtime) };
    }
#else
    /// @return nullopt: this system's reader is not written, so its children are judged by wall time alone.
    [[nodiscard]] std::optional<std::chrono::nanoseconds> processCpuTime(pid_t /*process*/) noexcept
    {
        return std::nullopt;
    }
#endif

    /// The system's accounting of a process's CPU time: processCpuTime() of its pid.
    class SystemChildCpuClock final: public IChildCpuClock
    {
      public:
        [[nodiscard]] std::optional<std::chrono::nanoseconds> cpuTimeOf(
            ChildProcess child) const noexcept override
        {
            return processCpuTime(static_cast<pid_t>(child.native));
        }
    };

    /// Waits for @p child, judging it by @p rule against its CPU time and the wall time since @p started;
    /// kills it once the rule says so.
    /// @return Its wait status, or TimedOut once it was killed, or why it could not be waited for.
    [[nodiscard]] std::expected<int, ProcessError> waitUntilEnded(pid_t child,
                                                                  KillRule const& rule,
                                                                  ProcessClocks clocks,
                                                                  core::SteadyTimePoint started,
                                                                  std::filesystem::path const& program)
    {
        auto pause = std::chrono::duration_cast<std::chrono::microseconds>(FirstWait);
        auto childJudge = ChildJudge { rule };
        while (true)
        {
            auto status = 0;
            auto const waited = ::waitpid(child, &status, WNOHANG);
            if (waited == child)
                return status;
            if (waited < 0 && errno != EINTR)
                return std::unexpected { ProcessError {
                    .kind = ProcessErrorKind::Output,
                    .detail = std::format("cannot wait for {}: {}", program.string(), systemError(errno)) } };
            auto const verdict = childJudge.look(
                clocks.cpu.cpuTimeOf(ChildProcess { .native = child }),
                std::chrono::duration_cast<std::chrono::nanoseconds>(clocks.wall.now() - started));
            if (verdict != KillVerdict::KeepRunning)
            {
                // A child that ended since the poll above is reported by its status, not as killed.
                if (::waitpid(child, &status, WNOHANG) == child)
                    return status;
                ::kill(child, SIGKILL);
                while (::waitpid(child, &status, 0) < 0 && errno == EINTR)
                {
                }
                return std::unexpected { ProcessError { .kind = ProcessErrorKind::TimedOut,
                                                        .detail =
                                                            killDetail(program, verdict, childJudge) } };
            }
            std::this_thread::sleep_for(pause);
            pause = std::min(pause * 2, std::chrono::duration_cast<std::chrono::microseconds>(LongestWait));
        }
    }
} // namespace

IChildCpuClock const& systemChildCpuClock() noexcept
{
    static auto const clock = SystemChildCpuClock {};
    return clock;
}

ChildProcess thisProcess() noexcept
{
    return ChildProcess { .native = ::getpid() };
}

std::expected<ProcessResult, ProcessError> ProcessRunner::run(std::filesystem::path const& program,
                                                              std::span<std::string const> arguments,
                                                              std::chrono::milliseconds timeout)
{
    auto const started = _wallClock->now();
    auto const stem = _scratchDirectory / std::format("process-{}-{}", ::getpid(), _runs++);
    auto const outputPath = std::filesystem::path { stem.string() + ".out" };
    auto const errorPath = std::filesystem::path { stem.string() + ".err" };

    auto const writeFlags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
    auto const input = Descriptor { ::open("/dev/null", O_RDONLY | O_CLOEXEC) };
    auto const output = Descriptor { ::open(outputPath.c_str(), writeFlags, S_IRUSR | S_IWUSR) };
    auto const error = Descriptor { ::open(errorPath.c_str(), writeFlags, S_IRUSR | S_IWUSR) };
    if (input.get() < 0 || output.get() < 0 || error.get() < 0)
    {
        auto const reason = systemError(errno);
        removeOutputs(outputPath, errorPath);
        return std::unexpected { ProcessError {
            .kind = ProcessErrorKind::NotStarted,
            .detail = std::format("cannot open the files of {}: {}", program.string(), reason) } };
    }
    // The child writes exec's errno here when exec fails; the pipe closes unwritten when exec succeeds.
    // pipe() and then FD_CLOEXEC, not pipe2(), which macOS lacks; no other thread of a test forks between.
    auto pipeEnds = std::array<int, 2> { -1, -1 };
    auto const piped = ::pipe(pipeEnds.data()) == 0;
    auto readEnd = Descriptor { pipeEnds[0] };
    auto writeEnd = Descriptor { pipeEnds[1] };
    if (!piped || ::fcntl(readEnd.get(), F_SETFD, FD_CLOEXEC) != 0
        || ::fcntl(writeEnd.get(), F_SETFD, FD_CLOEXEC) != 0)
    {
        auto const reason = systemError(errno);
        removeOutputs(outputPath, errorPath);
        return std::unexpected { ProcessError {
            .kind = ProcessErrorKind::NotStarted,
            .detail = std::format("cannot run {}: {}", program.string(), reason) } };
    }

    // Everything the child needs is made before it is forked: between fork and exec it may only call
    // async-signal-safe functions. execv() keeps this process's environment.
    auto storage = std::vector<std::string> { program.string() };
    storage.insert(storage.end(), arguments.begin(), arguments.end());
    auto argv = std::vector<char*> {};
    for (auto& argument: storage)
        argv.push_back(argument.data());
    argv.push_back(nullptr);

    auto const child = ::fork();
    if (child < 0)
    {
        auto const reason = systemError(errno);
        removeOutputs(outputPath, errorPath);
        return std::unexpected { ProcessError {
            .kind = ProcessErrorKind::NotStarted,
            .detail = std::format("cannot run {}: {}", program.string(), reason) } };
    }
    if (child == 0)
    {
        if (::dup2(input.get(), STDIN_FILENO) >= 0 && ::dup2(output.get(), STDOUT_FILENO) >= 0
            && ::dup2(error.get(), STDERR_FILENO) >= 0)
            ::execv(argv.front(), argv.data());
        auto const failure = errno;
        [[maybe_unused]] auto const written = ::write(writeEnd.get(), &failure, sizeof(failure));
        ::_exit(CannotExecute);
    }
    writeEnd.close();
    auto failure = 0;
    auto received = ::ssize_t { 0 };
    do
        received = ::read(readEnd.get(), &failure, sizeof(failure));
    while (received < 0 && errno == EINTR);

    auto const status = waitUntilEnded(child,
                                       killRuleFor(timeout, _killPolicy),
                                       ProcessClocks { .cpu = *_cpuClock, .wall = *_wallClock },
                                       started,
                                       program);
    if (std::cmp_equal(received, sizeof(failure)))
    {
        removeOutputs(outputPath, errorPath);
        return std::unexpected { ProcessError {
            .kind = ProcessErrorKind::NotStarted,
            .detail = std::format("cannot run {}: {}", program.string(), systemError(failure)) } };
    }
    if (!status)
    {
        removeOutputs(outputPath, errorPath);
        return std::unexpected { status.error() };
    }
    if (WIFSIGNALED(*status))
    {
        removeOutputs(outputPath, errorPath);
        return std::unexpected { ProcessError {
            .kind = ProcessErrorKind::Killed,
            .detail = std::format("{} ended by signal {}", program.string(), WTERMSIG(*status)) } };
    }
    return readOutputs(outputPath, errorPath, WEXITSTATUS(*status));
}

} // namespace isoline::differential
