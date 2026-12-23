// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/compat/Wasi029.hpp>

#include <limits>
#include <new>
#include <utility>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/generated/io/error.hpp>
#include <isoline/wasi/generated/io/poll.hpp>
#include <isoline/wasi/generated/io/streams.hpp>

namespace isoline::wasi::compat
{

namespace
{
    /// The failure of a call the host had no memory for.
    [[nodiscard]] isoline::api::HostFailure memoryExhausted() noexcept
    {
        return hostFailure(WasiHostFailure::HostMemoryExhausted);
    }

    /// A row that defines @p Define's interface with the host @p Host of the hosts (none for an interface of
    /// types and resources alone).
    template <auto Define, auto Host>
    [[nodiscard]] std::expected<void, component::api::LinkerError> defineRow(component::api::Linker& linker,
                                                                             Wasi029Hosts const& hosts)
    {
        if constexpr (Host == nullptr)
            return Define(linker, hosts.types, nullptr, hosts.recorder);
        else
            return Define(linker, hosts.types, hosts.*Host, hosts.recorder);
    }

    /// D13's exception, one row per interface: a used interface before its user.
    constexpr auto Rows = std::to_array<Wasi029Row>({
        { .interface = "wasi:io/error@0.2.9", .define = &defineRow<&io::error::define, nullptr> },
        { .interface = "wasi:io/poll@0.2.9", .define = &defineRow<&io::poll::define, &Wasi029Hosts::poll> },
        { .interface = "wasi:io/streams@0.2.9", .define = &defineRow<&io::streams::define, nullptr> },
        { .interface = "wasi:clocks/monotonic-clock@0.2.9",
          .define = &defineRow<&clocks029::monotonicClock::define, &Wasi029Hosts::clock> },
        { .interface = "wasi:cli/environment@0.2.9",
          .define = &defineRow<&cli029::environment::define, &Wasi029Hosts::cli> },
        { .interface = "wasi:cli/exit@0.2.9",
          .define = &defineRow<&cli029::exit::define, &Wasi029Hosts::cli> },
        { .interface = "wasi:cli/stdin@0.2.9",
          .define = &defineRow<&cli029::stdinInterface::define, &Wasi029Hosts::stdio> },
        { .interface = "wasi:cli/stdout@0.2.9",
          .define = &defineRow<&cli029::stdoutInterface::define, &Wasi029Hosts::stdio> },
        { .interface = "wasi:cli/stderr@0.2.9",
          .define = &defineRow<&cli029::stderrInterface::define, &Wasi029Hosts::stdio> },
        { .interface = "wasi:cli/terminal-input@0.2.9",
          .define = &defineRow<&cli029::terminalInput::define, nullptr> },
        { .interface = "wasi:cli/terminal-output@0.2.9",
          .define = &defineRow<&cli029::terminalOutput::define, nullptr> },
        { .interface = "wasi:cli/terminal-stdin@0.2.9",
          .define = &defineRow<&cli029::terminalStdin::define, &Wasi029Hosts::terminals> },
        { .interface = "wasi:cli/terminal-stdout@0.2.9",
          .define = &defineRow<&cli029::terminalStdout::define, &Wasi029Hosts::terminals> },
        { .interface = "wasi:cli/terminal-stderr@0.2.9",
          .define = &defineRow<&cli029::terminalStderr::define, &Wasi029Hosts::terminals> },
    });
} // namespace

HostMonotonicClock029::HostMonotonicClock029(WasiServices const& services,
                                             generated::ResourceTypes const& types) noexcept:
    _clock { services }, _loop { &services.loop }, _types { &types }
{
}

typed::HostResult<clocks029::monotonicClock::Instant> HostMonotonicClock029::now(
    typed::HostCall& call) noexcept
{
    return _clock.now(call);
}

typed::HostResult<clocks029::monotonicClock::Duration> HostMonotonicClock029::resolution(
    typed::HostCall& call) noexcept
{
    return _clock.getResolution(call);
}

typed::HostResult<typed::Own<io::poll::IPollable>> HostMonotonicClock029::subscribeInstant(
    typed::HostCall& call, clocks029::monotonicClock::Instant when) noexcept
{
    try
    {
        return adoptPollable(call, *_types, std::make_shared<TimerReadiness>(*_loop, when));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

typed::HostResult<typed::Own<io::poll::IPollable>> HostMonotonicClock029::subscribeDuration(
    typed::HostCall& call, clocks029::monotonicClock::Duration when) noexcept
{
    auto const start = clocks::markOf(_loop->clock().now());
    auto const deadline = when > std::numeric_limits<clocks::Mark>::max() - start
                              ? std::numeric_limits<clocks::Mark>::max()
                              : start + when;
    return subscribeInstant(call, deadline);
}

typed::HostResult<std::vector<std::tuple<std::string, std::string>>> HostCli029::getEnvironment(
    typed::HostCall& call) noexcept
{
    return _environment.getEnvironment(call);
}

typed::HostResult<std::vector<std::string>> HostCli029::getArguments(typed::HostCall& call) noexcept
{
    return _environment.getArguments(call);
}

typed::HostResult<std::optional<std::string>> HostCli029::initialCwd(typed::HostCall& call) noexcept
{
    return _environment.getInitialCwd(call);
}

typed::HostResult<void> HostCli029::exit(typed::HostCall& call,
                                         std::expected<typed::Unit, typed::Unit> status) noexcept
{
    return _exit.exit(call, status);
}

HostStdio029::HostStdio029(WasiServices const& services,
                           WasiLimits const& limits,
                           generated::ResourceTypes const& types) noexcept:
    _loop { &services.loop }, _limits { limits }, _types { &types }
{
}

typed::HostResult<typed::Own<io::streams::IInputStream>> HostStdio029::getStdin(
    typed::HostCall& call) noexcept
{
    try
    {
        return call.adopt<io::streams::IInputStream>(
            _types->ioStreamsInputStream,
            std::make_unique<HostInputStream>(
                call.state<WasiContext>().standardInputReader(),
                StreamShares { .types = _types, .loop = _loop, .limits = _limits }));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

typed::HostResult<typed::Own<io::streams::IOutputStream>> HostStdio029::getStdout(
    typed::HostCall& call) noexcept
{
    return outputStream(call, &WasiContext::standardOutput);
}

typed::HostResult<typed::Own<io::streams::IOutputStream>> HostStdio029::getStderr(
    typed::HostCall& call) noexcept
{
    return outputStream(call, &WasiContext::standardError);
}

typed::HostResult<typed::Own<io::streams::IOutputStream>> HostStdio029::outputStream(
    typed::HostCall& call, cli::ContextOutput output) const noexcept
{
    try
    {
        return call.adopt<io::streams::IOutputStream>(
            _types->ioStreamsOutputStream,
            std::make_unique<HostOutputStream>(
                (call.state<WasiContext>().*output)(),
                StreamShares { .types = _types, .loop = _loop, .limits = _limits }));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

HostTerminals029::HostTerminals029(WasiServices const& services,
                                   generated::ResourceTypes const& types) noexcept:
    _presence { services.terminals }, _types { &types }
{
}

typed::HostResult<std::optional<typed::Own<cli029::terminalInput::ITerminalInput>>> HostTerminals029::
    getTerminalStdin(typed::HostCall& call) noexcept
{
    return cli::terminalOf<cli029::terminalInput::ITerminalInput, TerminalInput029>(
        call, _types->cliV029TerminalInputTerminalInput, _presence.input);
}

typed::HostResult<std::optional<typed::Own<cli029::terminalOutput::ITerminalOutput>>> HostTerminals029::
    getTerminalStdout(typed::HostCall& call) noexcept
{
    return cli::terminalOf<cli029::terminalOutput::ITerminalOutput, TerminalOutput029>(
        call, _types->cliV029TerminalOutputTerminalOutput, _presence.output);
}

typed::HostResult<std::optional<typed::Own<cli029::terminalOutput::ITerminalOutput>>> HostTerminals029::
    getTerminalStderr(typed::HostCall& call) noexcept
{
    return cli::terminalOf<cli029::terminalOutput::ITerminalOutput, TerminalOutput029>(
        call, _types->cliV029TerminalOutputTerminalOutput, _presence.error);
}

std::span<Wasi029Row const> wasi029Rows() noexcept
{
    return Rows;
}

Wasi029Hosts makeWasi029Hosts(WasiServices const& services,
                              WasiLimits const& limits,
                              generated::ResourceTypes const& types)
{
    return Wasi029Hosts {
        .types = types,
        .recorder = services.recorder,
        .poll = std::make_shared<HostPoll>(types),
        .clock = std::make_shared<HostMonotonicClock029>(services, types),
        .cli = std::make_shared<HostCli029>(),
        .stdio = std::make_shared<HostStdio029>(services, limits, types),
        .terminals = std::make_shared<HostTerminals029>(services, types),
    };
}

std::expected<void, component::api::LinkerError> defineWasi029(component::api::Linker& linker,
                                                               Wasi029Hosts const& hosts)
{
    for (auto const& row: Rows)
        if (auto defined = row.define(linker, hosts); !defined)
            return defined;
    return {};
}

} // namespace isoline::wasi::compat
