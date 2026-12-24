// SPDX-License-Identifier: Apache-2.0
#pragma once
// What the WASI host reaches the operating system through (P14a D8): every clock, random source, file system
// and standard stream is injected, so that nothing in isoline::wasi reads the process's environment, time,
// randomness or files on its own (the lint wasi-no-ambient-io holds it to that). The network too (P14b D3):
// every lookup and every socket passes the WasiHost's network policy, in the resolver and the socket factory.

#include <core/Random.hpp>
#include <core/async/IExecutor.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/StandardStreams.hpp>
#include <core/platform/Clock.hpp>

#include <cstdint>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/wasi/policy/PolicedSocketFactory.hpp>

namespace isoline::wasi
{

namespace typed = ::isoline::component::api::typed;

/// Whether a standard stream is a terminal.
enum class Terminal : uint8_t
{
    Absent,  ///< It is not a terminal (a pipe, a file, nothing).
    Present, ///< It is a terminal: wasi:cli/terminal-* gives the guest a terminal handle for it.
};

/// Which of the standard streams are terminals.
struct TerminalPresence
{
    Terminal input = Terminal::Absent;  ///< Standard input.
    Terminal output = Terminal::Absent; ///< Standard output.
    Terminal error = Terminal::Absent;  ///< Standard error.
};

/// Records which bound functions a run reached (`--wasi-call-log`, D11): the generated glue reports every
/// call of an import and every call of an export binder to it; the host's own classes never do.
class ICallRecorder: public component::api::typed::ICallObserver
{
  protected:
    ICallRecorder() = default;
    ICallRecorder(ICallRecorder const&) = default;
    ICallRecorder& operator=(ICallRecorder const&) = default;
    ICallRecorder(ICallRecorder&&) = default;
    ICallRecorder& operator=(ICallRecorder&&) = default;
};

/// The services the WASI host is built over (D8): a plain struct of references, so that an embedder (the CLI,
/// the C API) supplies native ones (makeNativeWasiServices()) and a test supplies doubles. Each outlives the
/// host and every store it serves.
struct WasiServices
{
    core::net::EventLoop& loop;       ///< Where host tasks run; its clock is the monotonic clock.
    core::async::IExecutor& blocking; ///< Where blocking calls run.
    core::fs::IDescriptorFileSystem&
        fileSystem;                         ///< Opens the preopens; every guest path resolves beneath one.
    core::fs::PathPolicy const& pathPolicy; ///< The host file system's name rules.
    core::IRandom& random;                  ///< wasi:random/random: cryptographically secure.
    core::IRandom& insecureRandom;          ///< wasi:random/insecure and the insecure seed.
    core::platform::IWallClock const& wallClock; ///< wasi:clocks/system-clock.
    core::net::IInputStream& standardInput;      ///< wasi:cli/stdin.
    core::net::IOutputStream& standardOutput;    ///< wasi:cli/stdout, written through.
    core::net::IOutputStream& standardError;     ///< wasi:cli/stderr, written through.
    /// wasi:sockets/ip-name-lookup: policed (P14b D3), the WasiHost's network policy inside it; Grants has
    /// none.
    core::net::IAsyncAddressResolver& resolver;
    policy::ISocketFactory& sockets;   ///< wasi:sockets TCP and UDP: policed (P14b D3) as the resolver is.
    TerminalPresence terminals {};     ///< Which standard streams are terminals.
    ICallRecorder* recorder = nullptr; ///< Sees every bound call; none when null.
};

} // namespace isoline::wasi
