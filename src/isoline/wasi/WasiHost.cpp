// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/WasiHost.hpp>

#include <utility>

#include <isoline/wasi/cli/HostCli.hpp>
#include <isoline/wasi/clocks/HostClocks.hpp>
#include <isoline/wasi/compat/Wasi029.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>
#include <isoline/wasi/generated/clocks/monotonicClock.hpp>
#include <isoline/wasi/generated/clocks/systemClock.hpp>
#include <isoline/wasi/generated/clocks/types.hpp>
#include <isoline/wasi/generated/random/insecure.hpp>
#include <isoline/wasi/generated/random/insecureSeed.hpp>
#include <isoline/wasi/generated/random/random.hpp>
#include <isoline/wasi/generated/sockets/ipNameLookup.hpp>
#include <isoline/wasi/generated/sockets/types.hpp>
#include <isoline/wasi/random/HostRandom.hpp>
#include <isoline/wasi/sockets/HostNameLookup.hpp>
#include <isoline/wasi/sockets/HostTcpSocket.hpp>

namespace isoline::wasi
{

WasiHost::WasiHost(WasiServices services, WasiLimits limits):
    _services { services },
    _limits { limits },
    _types { std::make_shared<generated::ResourceTypes const>(generated::ResourceTypes::create()) }
{
}

std::expected<void, component::api::LinkerError> WasiHost::define(component::api::Linker& linker) const
{
    auto* const recorder = _services.recorder;
    auto const& types = *_types;
    auto const randomHost = std::make_shared<random::HostRandom>(_services, _limits);
    auto const monotonic = std::make_shared<clocks::HostMonotonicClock>(_services);
    auto const system = std::make_shared<clocks::HostSystemClock>(_services);
    return generated::random::random::define(linker, types, randomHost, recorder)
        .and_then([&] { return generated::random::insecure::define(linker, types, randomHost, recorder); })
        .and_then(
            [&] { return generated::random::insecureSeed::define(linker, types, randomHost, recorder); })
        .and_then([&] { return generated::clocks::types::define(linker, types, nullptr, recorder); })
        .and_then(
            [&] { return generated::clocks::monotonicClock::define(linker, types, monotonic, recorder); })
        .and_then([&] { return generated::clocks::systemClock::define(linker, types, system, recorder); })
        .and_then([&] { return defineCli(linker); })
        .and_then([&] { return generated::filesystem::types::define(linker, types, nullptr, recorder); })
        .and_then([&] {
            return generated::filesystem::preopens::define(
                linker,
                types,
                std::make_shared<filesystem::HostPreopens>(
                    filesystem::descriptorEnvironment(_services, _limits, types)),
                recorder);
        })
        .and_then([&] {
            return generated::sockets::types::define(
                linker,
                types,
                std::make_shared<sockets::HostSockets>(sockets::socketEnvironment(_services, _limits, types)),
                recorder);
        })
        .and_then([&] {
            return generated::sockets::ipNameLookup::define(
                linker, types, std::make_shared<sockets::HostNameLookup>(_services, _limits), recorder);
        })
        .and_then([&] {
            return compat::defineWasi029(linker, compat::makeWasi029Hosts(_services, _limits, types));
        });
}

std::expected<void, component::api::LinkerError> WasiHost::defineCli(component::api::Linker& linker) const
{
    namespace cliBindings = generated::cli;
    auto* const recorder = _services.recorder;
    auto const& types = *_types;
    auto const terminals = std::make_shared<cli::HostTerminals>(_services, types);
    return cliBindings::types::define(linker, types, nullptr, recorder)
        .and_then([&] {
            return cliBindings::environment::define(
                linker, types, std::make_shared<cli::HostEnvironment>(), recorder);
        })
        .and_then([&] {
            return cliBindings::exit::define(linker, types, std::make_shared<cli::HostExit>(), recorder);
        })
        .and_then([&] {
            return cliBindings::stdinInterface::define(
                linker, types, std::make_shared<cli::HostStdin>(_services, _limits), recorder);
        })
        .and_then([&] {
            return cliBindings::stdoutInterface::define(
                linker, types, std::make_shared<cli::HostStdout>(_services, _limits), recorder);
        })
        .and_then([&] {
            return cliBindings::stderrInterface::define(
                linker, types, std::make_shared<cli::HostStderr>(_services, _limits), recorder);
        })
        .and_then([&] { return cliBindings::terminalInput::define(linker, types, nullptr, recorder); })
        .and_then([&] { return cliBindings::terminalOutput::define(linker, types, nullptr, recorder); })
        .and_then([&] { return cliBindings::terminalStdin::define(linker, types, terminals, recorder); })
        .and_then([&] { return cliBindings::terminalStdout::define(linker, types, terminals, recorder); })
        .and_then([&] { return cliBindings::terminalStderr::define(linker, types, terminals, recorder); });
}

} // namespace isoline::wasi
