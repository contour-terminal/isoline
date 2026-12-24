// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ComponentSupport.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <mutex>
#include <new>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

#include <isoline/cli/NetworkOptions.hpp>
#include <isoline/cli/VerbSupport.hpp>

namespace isoline::cli
{

namespace
{
    /// The gated features a component `run` takes beyond WASI 0.3's own: the async built-ins and stackful
    /// lifts a toolchain's async guests use, and error contexts. Adding one is adding a row.
    constexpr auto RunFeatureRows = std::to_array<component::ComponentFeature>({
        component::ComponentFeature::MoreAsyncBuiltins,
        component::ComponentFeature::StackfulAsync,
        component::ComponentFeature::ErrorContext,
    });

    /// The words of a grant's refusal (D9).
    struct GrantRefusalRow
    {
        wasi::GrantRefusal refusal; ///< Why.
        std::string_view words;     ///< What the diagnostic says of it.
    };

    /// One row per GrantRefusal.
    constexpr auto GrantRefusalRows = std::to_array<GrantRefusalRow>({
        { .refusal = wasi::GrantRefusal::IsKeyDirectory, .words = "it is the key directory" },
        { .refusal = wasi::GrantRefusal::ContainsKeyDirectory, .words = "it contains the key directory" },
        { .refusal = wasi::GrantRefusal::InsideKeyDirectory, .words = "it lies inside the key directory" },
        { .refusal = wasi::GrantRefusal::IdentityUnavailable,
          .words = "the file system cannot tell whether it holds the key directory" },
    });

    /// The words of @p refusal.
    [[nodiscard]] std::string_view wordsOf(wasi::GrantRefusal refusal)
    {
        auto const row = std::ranges::find(GrantRefusalRows, refusal, &GrantRefusalRow::refusal);
        return row == GrantRefusalRows.end() ? std::string_view { "refused" } : row->words;
    }

} // namespace

component::ComponentFeatureSet componentRunFeatures() noexcept
{
    auto features = component::ComponentFeatureSet::wasi03();
    for (auto const feature: RunFeatureRows)
        features = features.with(feature);
    return features;
}

bool exportsInterface(component::api::Component const& component, std::string_view prefix)
{
    return std::ranges::any_of(component.exports(), [prefix](component::api::ExternDescription const& entry) {
        return entry.name.str().starts_with(prefix);
    });
}

/// The failure of a WASI context that could not be made.
Failure setupFailure(wasi::WasiSetupError const& error,
                     std::string_view input,
                     ToolKeyDirectory const& keyDirectory)
{
    auto const message = wasi::messageOf(error.failure);
    switch (error.failure)
    {
        case wasi::WasiSetupFailure::GrantRefused:
            return Failure { .refusal = Refusal::GrantRefused,
                             .message = std::format(
                                 "{}: error: {} {}: {} ({})",
                                 input,
                                 message,
                                 error.subject,
                                 wordsOf(error.refusal.value_or(wasi::GrantRefusal::IdentityUnavailable)),
                                 core::pathToUtf8(keyDirectory.path)) };
        case wasi::WasiSetupFailure::PreopenFailed:
            return Failure { .refusal = Refusal::GrantRefused,
                             .message = std::format("{}: error: {} {}: {}",
                                                    input,
                                                    message,
                                                    error.subject,
                                                    error.cause ? error.cause->toString() : std::string {}) };
        case wasi::WasiSetupFailure::TooManyPreopens:
        case wasi::WasiSetupFailure::ArgumentsTooLarge:
        case wasi::WasiSetupFailure::EnvironmentTooLarge:
            return Failure { .refusal = Refusal::CommandLine,
                             .message = std::format("{}: error: {} ({})", input, message, error.subject) };
        case wasi::WasiSetupFailure::StandardStreamsFailed:
        case wasi::WasiSetupFailure::FileSystemFailed: break;
    }
    return Failure { .refusal = Refusal::HostFailure,
                     .message = std::format("{}: error: {}: {}", input, message, error.subject) };
}

/// The failure of an instantiation the store refused.
Failure instantiateRefusal(component::api::InstantiateComponentError const& error, std::string_view input)
{
    return std::visit(
        core::Overloaded {
            [&](component::api::UnsatisfiedImport const& import) {
                return Failure { .refusal = Refusal::ImportsUnprovided,
                                 .message =
                                     std::format("{}: error: unsatisfied import `{}`", input, import.name) };
            },
            [&](component::api::ImportTypeMismatch const& import) {
                return Failure { .refusal = Refusal::ImportsUnprovided,
                                 .message = std::format("{}: error: import `{}` is not of the type this "
                                                        "build provides: {}",
                                                        input,
                                                        import.name,
                                                        import.detail) };
            },
            [&](component::runtime::InstantiationFailure const& failure) {
                if (auto const* const trap = std::get_if<component::canonical::Trap>(&failure.detail))
                    return Failure { .refusal = Refusal::Trapped,
                                     .message = std::format("{}: trap: {}", input, trap->message()) };
                if (failure.kind == component::runtime::InstantiationFailureKind::HostMemoryExhausted)
                    return Failure { .refusal = Refusal::OutOfMemory,
                                     .message = std::format("{}: error: out of memory", input) };
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message =
                                     std::format("{}: error: the component cannot be instantiated", input) };
            },
            [&](auto const& /*internal*/) {
                return Failure { .refusal = Refusal::InternalError,
                                 .message = std::format("{}: error: internal error: the instantiation was "
                                                        "refused",
                                                        input) };
            },
        },
        error);
}

/// Writes the WASI functions a run reached to @p path (`--wasi-call-log`).
std::expected<void, Failure> writeCallLog(VerbContext const& context,
                                          std::string_view path,
                                          wasi::CallLog const& log)
{
    auto const lines = log.lines();
    auto const bytes = std::span { reinterpret_cast<std::byte const*>(lines.data()), lines.size() };
    if (!context.files.write(path, bytes))
        return fail(Refusal::Unwritable, std::format("{}: error: cannot write the call log", path));
    return {};
}

WrittenCallLog::WrittenCallLog(IFileAccess& files, std::string path):
    _files { files }, _path { std::move(path) }
{
}

void WrittenCallLog::reached(component::api::typed::BoundFunction const& function) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    auto const before = _log.size();
    _log.reached(function);
    if (_log.size() == before)
        return;
    try
    {
        auto const lines = _log.lines();
        std::ignore = _files.write(_path, std::as_bytes(std::span { lines }));
    }
    catch (std::bad_alloc const&)
    {
        // The final writeCallLog() writes it whole, or reports why it cannot: never the call's failure.
        return;
    }
}

core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> ClosedStandardInput::read(
    std::size_t /*maxBytes*/)
{
    co_return core::net::StreamRead { .bytes = {}, .end = core::net::InputEnd::Reached };
}

ComponentNetwork::ComponentNetwork(core::net::EventLoop& loop,
                                   core::net::IAsyncAddressResolver& resolver,
                                   wasi::policy::NetworkPolicy policy,
                                   std::shared_ptr<core::net::ITlsContext> tls):
    _system { core::net::makeConnector(loop, _literals) },
    _policed { wasi::policy::makePolicedConnector(*_system, resolver, loop, std::move(policy)) },
    _tls { std::move(tls) }
{
}

wasi::http::WasiHttpServices ComponentNetwork::services() noexcept
{
    return wasi::http::WasiHttpServices { .connector = *_policed, .tls = _tls.get() };
}

core::async::Task<std::expected<std::shared_ptr<core::net::ITlsContext>, Failure>> clientTlsFor(
    VerbContext context, VerbArguments arguments, core::async::IExecutor* blocking)
{
    auto const& input = arguments.input;
    auto settings = tlsSettingsFrom(arguments);
    if (!settings)
        co_return std::unexpected { Failure { .refusal = Refusal::CommandLine,
                                              .message =
                                                  std::format("{}: error: {}", input, settings.error()) } };
    auto const* const files = context.environment.platformFileSystem;
    auto const* const environment = context.environment.processEnvironment;
    auto* const loop = context.environment.loop;
    if (!wasi::http::hasTls() || files == nullptr || environment == nullptr || loop == nullptr)
        co_return std::shared_ptr<core::net::ITlsContext> {};
    // uncovered-begin(no-tls-in-coverage)
    auto made = co_await wasi::http::makeClientTls(
        std::move(*settings),
        wasi::http::TlsServices {
            .files = *files, .environment = *environment, .home = *loop, .blocking = *blocking });
    if (!made)
        co_return std::unexpected { Failure {
            .refusal = Refusal::CommandLine,
            .message = std::format("{}: error: --tls-trust: {}", input, made.error()) } };
    co_return std::move(*made);
}
// uncovered-end(no-tls-in-coverage)

} // namespace isoline::cli
