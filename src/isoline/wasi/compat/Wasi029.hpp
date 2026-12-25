// SPDX-License-Identifier: Apache-2.0
#pragma once
// D13's exception (docs/conformance.md): the WASI 0.2.9 interfaces wasip3 toolchains still link, served from
// the 0.3 host, one row each in Wasi029Rows. Not general WASI 0.2 support: a row leaves the table once no
// toolchain links its interface, and the table goes with its last row.

#include <array>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/cli/HostCli.hpp>
#include <isoline/wasi/clocks/HostClocks.hpp>
#include <isoline/wasi/compat/HostIo.hpp>
#include <isoline/wasi/generated/ResourceTypes.hpp>
#include <isoline/wasi/generated/cliV029/environment.hpp>
#include <isoline/wasi/generated/cliV029/exit.hpp>
#include <isoline/wasi/generated/cliV029/stderrInterface.hpp>
#include <isoline/wasi/generated/cliV029/stdinInterface.hpp>
#include <isoline/wasi/generated/cliV029/stdoutInterface.hpp>
#include <isoline/wasi/generated/cliV029/terminalInput.hpp>
#include <isoline/wasi/generated/cliV029/terminalOutput.hpp>
#include <isoline/wasi/generated/cliV029/terminalStderr.hpp>
#include <isoline/wasi/generated/cliV029/terminalStdin.hpp>
#include <isoline/wasi/generated/cliV029/terminalStdout.hpp>
#include <isoline/wasi/generated/clocksV029/monotonicClock.hpp>

namespace isoline::wasi::compat
{

namespace cli029 = generated::cliV029;
namespace clocks029 = generated::clocksV029;

/// wasi:clocks/monotonic-clock@0.2.9: 0.3's clock (now, resolution); a subscription is a pollable over a
/// deadline on the loop.
class HostMonotonicClock029 final: public clocks029::monotonicClock::IHost
{
  public:
    /// @param services The services (their loop), which outlive the host.
    /// @param types The world's resource types, which outlive the host.
    HostMonotonicClock029(WasiServices const& services, generated::ResourceTypes const& types) noexcept;

    [[nodiscard]] typed::HostResult<clocks029::monotonicClock::Instant> now(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<clocks029::monotonicClock::Duration> resolution(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<io::poll::IPollable>> subscribeInstant(
        typed::HostCall& call, clocks029::monotonicClock::Instant when) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<io::poll::IPollable>> subscribeDuration(
        typed::HostCall& call, clocks029::monotonicClock::Duration when) noexcept override;

  private:
    clocks::HostMonotonicClock _clock;
    core::net::EventLoop* _loop;
    generated::ResourceTypes const* _types;
};

/// wasi:cli/environment@0.2.9 and exit@0.2.9: 0.3's, over the same context.
class HostCli029 final: public cli029::environment::IHost, public cli029::exit::IHost
{
  public:
    [[nodiscard]] typed::HostResult<std::vector<std::tuple<std::string, std::string>>> getEnvironment(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::vector<std::string>> getArguments(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<std::string>> initialCwd(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<void> exit(
        typed::HostCall& call, std::expected<typed::Unit, typed::Unit> status) noexcept override;

  private:
    cli::HostEnvironment _environment {};
    cli::HostExit _exit {};
};

/// wasi:cli/stdin@0.2.9, stdout@0.2.9 and stderr@0.2.9: streams over the context's standard streams, which
/// wasi:cli/std*@0.3.3 share.
class HostStdio029 final:
    public cli029::stdinInterface::IHost,
    public cli029::stdoutInterface::IHost,
    public cli029::stderrInterface::IHost
{
  public:
    /// @param services The services (their loop), which outlive the host.
    /// @param limits The caps.
    /// @param types The world's resource types, which outlive the host.
    HostStdio029(WasiServices const& services,
                 WasiLimits const& limits,
                 generated::ResourceTypes const& types) noexcept;

    [[nodiscard]] typed::HostResult<typed::Own<io::streams::IInputStream>> getStdin(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<io::streams::IOutputStream>> getStdout(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<io::streams::IOutputStream>> getStderr(
        typed::HostCall& call) noexcept override;

  private:
    /// An output-stream over the context's @p output.
    [[nodiscard]] typed::HostResult<typed::Own<io::streams::IOutputStream>> outputStream(
        typed::HostCall& call, cli::ContextOutput output) const noexcept;

    core::net::EventLoop* _loop;
    WasiLimits _limits;
    generated::ResourceTypes const* _types;
};

/// A terminal-input handle of WASI 0.2.9: it carries nothing but its existence.
class TerminalInput029 final: public cli029::terminalInput::ITerminalInput
{
};

/// A terminal-output handle of WASI 0.2.9: it carries nothing but its existence.
class TerminalOutput029 final: public cli029::terminalOutput::ITerminalOutput
{
};

/// wasi:cli/terminal-stdin@0.2.9, terminal-stdout@0.2.9 and terminal-stderr@0.2.9: as 0.3's, with 0.2.9's
/// handle types.
class HostTerminals029 final:
    public cli029::terminalStdin::IHost,
    public cli029::terminalStdout::IHost,
    public cli029::terminalStderr::IHost
{
  public:
    /// @param services Which standard streams are terminals.
    /// @param types The world's resource types, which outlive the host.
    HostTerminals029(WasiServices const& services, generated::ResourceTypes const& types) noexcept;

    [[nodiscard]] typed::HostResult<std::optional<typed::Own<cli029::terminalInput::ITerminalInput>>>
    getTerminalStdin(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<typed::Own<cli029::terminalOutput::ITerminalOutput>>>
    getTerminalStdout(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::optional<typed::Own<cli029::terminalOutput::ITerminalOutput>>>
    getTerminalStderr(typed::HostCall& call) noexcept override;

  private:
    TerminalPresence _presence;
    generated::ResourceTypes const* _types;
};

/// The hosts the rows define, made once per WasiHost::define().
struct Wasi029Hosts
{
    generated::ResourceTypes const& types;          ///< The world's resource types.
    component::api::typed::ICallObserver* recorder; ///< Sees every bound call; none when null.
    std::shared_ptr<HostPoll> poll;                 ///< wasi:io/poll.
    std::shared_ptr<HostMonotonicClock029> clock;   ///< wasi:clocks/monotonic-clock.
    std::shared_ptr<HostCli029> cli;                ///< wasi:cli/environment and exit.
    std::shared_ptr<HostStdio029> stdio;            ///< wasi:cli/stdin, stdout and stderr.
    std::shared_ptr<HostTerminals029> terminals;    ///< wasi:cli/terminal-*.
};

/// One row of D13's exception: an interface and how it is defined.
struct Wasi029Row
{
    std::string_view interface; ///< `ns:package/interface@0.2.9`.
    std::expected<void, component::api::LinkerError> (*define)(component::api::Linker& linker,
                                                               Wasi029Hosts const& hosts); ///< Defines it.
};

/// Every WASI 0.2.9 interface Isoline serves, in the order they are defined (a used type before its user):
/// the 14 that wasip3 toolchains link (tests/wasi/README.md), no other.
[[nodiscard]] std::span<Wasi029Row const> wasi029Rows() noexcept;

/// The hosts of the rows over @p services, @p limits and @p types (which outlive the definitions).
[[nodiscard]] Wasi029Hosts makeWasi029Hosts(WasiServices const& services,
                                            WasiLimits const& limits,
                                            generated::ResourceTypes const& types);

/// Defines every row on @p linker.
/// @return Nothing; or the linker's refusal.
[[nodiscard]] std::expected<void, component::api::LinkerError> defineWasi029(component::api::Linker& linker,
                                                                             Wasi029Hosts const& hosts);

} // namespace isoline::wasi::compat
