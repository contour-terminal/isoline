// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/IExecutor.hpp>
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IAsyncAddressResolver.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/StandardStreams.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/CallRecorder.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>
#include <isoline/wasi/policy/PolicedConnector.hpp>

// What `run` and `serve` share for a component (P14a Task 17, P14b Tasks 15-16): its features, the words of a
// refused setup or instantiation, the call log, and the wasi:http host over the WASI host's policed network.
namespace isoline::cli
{

/// WASI 0.3's features, and the gated ones a toolchain's async guests use (the async built-ins, stackful
/// lifts, error contexts).
/// @return The features a component is loaded and run with.
[[nodiscard]] component::ComponentFeatureSet componentRunFeatures() noexcept;

/// Whether @p component exports the interface whose name starts with @p prefix (`wasi:cli/run@`).
/// @return Whether it does. A bool, because it asks.
[[nodiscard]] bool exportsInterface(component::api::Component const& component, std::string_view prefix);

/// The failure of a WASI context that could not be made: a grant refused (naming the key directory), too many
/// grants, or the host's own failure.
/// @param error Why.
/// @param input The component's path, for the diagnostic.
/// @param keyDirectory The key directory the grants were checked against.
/// @return The failure.
[[nodiscard]] Failure setupFailure(wasi::WasiSetupError const& error,
                                   std::string_view input,
                                   ToolKeyDirectory const& keyDirectory);

/// The failure of an instantiation the store refused: an unsatisfied or mistyped import (naming it), a trap
/// in a start function, the host's memory, or an internal error.
/// @param error Why.
/// @param input The component's path, for the diagnostic.
/// @return The failure.
[[nodiscard]] Failure instantiateRefusal(component::api::InstantiateComponentError const& error,
                                         std::string_view input);

/// Writes the WASI functions a run reached to @p path (`--wasi-call-log`).
/// @return Nothing; or Unwritable.
[[nodiscard]] std::expected<void, Failure> writeCallLog(VerbContext const& context,
                                                        std::string_view path,
                                                        wasi::CallLog const& log);

/// The call log of `serve` (`--wasi-call-log`), written again each time it grows: a serve may end by a
/// termination it never hears (the wasi-testsuite runner ends it with TerminateProcess on Windows), so what
/// it reached must be on disk before the response that reached it is. Each write replaces the file whole (a
/// kill within one leaves the previous log); one that fails is left to the final writeCallLog() to report.
class WrittenCallLog final: public wasi::ICallRecorder
{
  public:
    /// @param files Where the log is written; outlives this.
    /// @param path The log's path.
    WrittenCallLog(IFileAccess& files, std::string path);

    /// Records @p function, and writes the log when it is new. Any thread.
    void reached(component::api::typed::BoundFunction const& function) noexcept override;

    /// What was reached.
    [[nodiscard]] wasi::CallLog const& log() const noexcept { return _log; }

  private:
    IFileAccess& _files;
    std::string _path;
    wasi::CallLog _log;
    std::mutex _mutex; ///< Orders the writes, so that a later one never loses to an earlier.
};

/// A standard input that is at its end at once: a service's (the WIT of the service world gives it none).
class ClosedStandardInput final: public core::net::IInputStream
{
  public:
    [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
        std::size_t maxBytes) override;
};

/// The network of a component's wasi:http (P14b D3, D7): the system's connector dialing literal addresses
/// only, behind the policed connector, which resolves through the WASI host's policed resolver and checks
/// every address against the policy; and the client TLS context. One per WasiHost.
class ComponentNetwork
{
  public:
    /// @param loop Where every connection runs; outlives it.
    /// @param resolver The WASI host's policed resolver (WasiServices::resolver); outlives it.
    /// @param policy The WASI host's network policy.
    /// @param tls The client TLS context; null: `https` is configuration-error.
    ComponentNetwork(core::net::EventLoop& loop,
                     core::net::IAsyncAddressResolver& resolver,
                     wasi::policy::NetworkPolicy policy,
                     std::shared_ptr<core::net::ITlsContext> tls);

    ComponentNetwork(ComponentNetwork const&) = delete;
    ComponentNetwork& operator=(ComponentNetwork const&) = delete;
    ComponentNetwork(ComponentNetwork&&) = delete;
    ComponentNetwork& operator=(ComponentNetwork&&) = delete;
    ~ComponentNetwork() = default;

    /// The wasi:http services over this network; valid while it lives.
    [[nodiscard]] wasi::http::WasiHttpServices services() noexcept;

  private:
    core::net::InlineAddressResolver _literals {};
    std::unique_ptr<core::net::IConnector> _system;
    std::unique_ptr<core::net::IConnector> _policed;
    std::shared_ptr<core::net::ITlsContext> _tls;
};

/// The client TLS context `--tls-trust` asks for (D8): none in a build without TLS, or where the tool has no
/// file system to read trust from.
/// @param context The verb's environment: the file system and the process's environment trust is read with.
/// @param arguments The command line.
/// @param blocking Where trust is read and chains verified; outlives the context.
/// @return The context (null without TLS); or the failure, naming what could not be trusted (CommandLine).
[[nodiscard]] core::async::Task<std::expected<std::shared_ptr<core::net::ITlsContext>, Failure>> clientTlsFor(
    VerbContext context, VerbArguments arguments, core::async::IExecutor* blocking);

} // namespace isoline::cli
