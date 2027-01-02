// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/WasiHttp.hpp>

#include <core/Assert.hpp>

#include <utility>
#include <variant>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/Guarded.hpp>
#include <isoline/wasi/http/HostService.hpp>

namespace isoline::wasi::http
{

namespace types = generated::http::types;

HostHttpTypes::HostHttpTypes(WasiHost const& host, WasiHttpServices http):
    _host { &host },
    _environment { .fieldsType = host.resourceTypes().httpTypesFields,
                   .requestOptionsType = host.resourceTypes().httpTypesRequestOptions,
                   .limits = FieldsLimits::of(http.limits) }
{
}

typed::HostResult<std::unique_ptr<types::IFields>> HostHttpTypes::makeFields(typed::HostCall& call) noexcept
{
    return guarded([&]() -> typed::HostResult<std::unique_ptr<types::IFields>> {
        auto data = chargedFieldsData(FieldsData {}, call.state<WasiContext>().httpBytes());
        if (data == nullptr)
            return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
        return std::make_unique<HostFields>(
            std::move(data), FieldsMutability::Mutable, _environment.fields());
    });
}

typed::HostResult<std::expected<typed::Own<types::IFields>, HeaderError>> HostHttpTypes::fieldsFromList(
    typed::HostCall& call, std::vector<std::tuple<FieldName, FieldValue>> entries) noexcept
{
    using Result = std::expected<typed::Own<types::IFields>, HeaderError>;
    return guarded([&]() -> typed::HostResult<Result> {
        auto data = fieldsDataOf(std::move(entries), _environment.limits);
        if (!data)
            return Result { std::unexpect, headerErrorOf(data.error()) };
        auto charged = chargedFieldsData(std::move(*data), call.state<WasiContext>().httpBytes());
        if (charged == nullptr)
            return Result { std::unexpect, headerErrorOf(HeaderRefusal::SizeExceeded) };
        return call
            .adopt<types::IFields>(_environment.fieldsType,
                                   std::make_unique<HostFields>(
                                       std::move(charged), FieldsMutability::Mutable, _environment.fields()))
            .transform([](auto own) { return Result { std::move(own) }; });
    });
}

typed::HostResult<std::unique_ptr<types::IRequestOptions>> HostHttpTypes::makeRequestOptions(
    typed::HostCall& /*call*/) noexcept
{
    return guarded([&] {
        return typed::HostResult<std::unique_ptr<types::IRequestOptions>> {
            std::make_unique<HostRequestOptions>(
                std::make_shared<OptionsData>(), OptionsMutability::Mutable, _environment.requestOptionsType)
        };
    });
}

typed::HostResult<std::tuple<typed::Own<types::IRequest>, component::api::HostFuture<BodyResult>>>
HostHttpTypes::requestNew(typed::HostCall& call,
                          typed::Own<types::IFields> headers,
                          std::optional<typed::PassedStream<uint8_t>> contents,
                          typed::PassedFuture<TrailersResult> trailers,
                          std::optional<typed::Own<types::IRequestOptions>> options) noexcept
{
    using Result = std::tuple<typed::Own<types::IRequest>, component::api::HostFuture<BodyResult>>;
    return guarded([&]() -> typed::HostResult<Result> {
        auto data = releasedHeaders(call, headers);
        if (!data)
            return std::unexpected { data.error() }; // uncovered(own-argument-held)
        auto optionsData = std::shared_ptr<OptionsData> {};
        if (options)
        {
            auto released = call.release<types::IRequestOptions>(
                _host->resourceTypes().httpTypesRequestOptions, *options);
            if (!released)
                return std::unexpected { released.error() }; // uncovered(own-argument-held)
            optionsData = dynamic_cast<HostRequestOptions const&>(**released).data();
        }
        auto charge = HostBytesCharge { call.state<WasiContext>().httpBytes() };
        if (charge.resize(requestHeldBytes(RequestLine {})) == BudgetAnswer::Refused)
            // uncovered-begin(message-charge-refused)
            return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
        // uncovered-end(message-charge-refused)
        auto body = adoptedBody(call, contents, trailers);
        if (!body)
            return std::unexpected { body.error() }; // uncovered(store-refused-end)
        auto own = call.adopt<types::IRequest>(_host->resourceTypes().httpTypesRequest,
                                               std::make_unique<HostRequest>(RequestLine {},
                                                                             std::move(*data),
                                                                             std::move(optionsData),
                                                                             std::move(body->body),
                                                                             _environment,
                                                                             std::move(charge)));
        if (!own)
            return std::unexpected { own.error() }; // uncovered(store-refused-own)
        return Result { std::move(*own), std::move(body->result) };
    });
}

typed::HostResult<ConsumedStreams> HostHttpTypes::requestConsumeBody(
    typed::HostCall& call,
    typed::Own<types::IRequest> thisParameter,
    typed::PassedFuture<BodyResult> res) noexcept
{
    return guarded([&]() -> typed::HostResult<ConsumedStreams> {
        auto released = call.release<types::IRequest>(_host->resourceTypes().httpTypesRequest, thisParameter);
        if (!released)
            return std::unexpected { released.error() }; // uncovered(own-argument-held)
        return consumed(call, dynamic_cast<HostRequest&>(**released).takeBody(), res);
    });
}

typed::HostResult<std::tuple<typed::Own<types::IResponse>, component::api::HostFuture<BodyResult>>>
HostHttpTypes::responseNew(typed::HostCall& call,
                           typed::Own<types::IFields> headers,
                           std::optional<typed::PassedStream<uint8_t>> contents,
                           typed::PassedFuture<TrailersResult> trailers) noexcept
{
    using Result = std::tuple<typed::Own<types::IResponse>, component::api::HostFuture<BodyResult>>;
    return guarded([&]() -> typed::HostResult<Result> {
        auto data = releasedHeaders(call, headers);
        if (!data)
            return std::unexpected { data.error() }; // uncovered(own-argument-held)
        auto charge = HostBytesCharge { call.state<WasiContext>().httpBytes() };
        if (charge.resize(sizeof(HostResponse)) == BudgetAnswer::Refused)
            // uncovered-begin(message-charge-refused)
            return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
        // uncovered-end(message-charge-refused)
        auto body = adoptedBody(call, contents, trailers);
        if (!body)
            return std::unexpected { body.error() }; // uncovered(store-refused-end)
        auto own = call.adopt<types::IResponse>(_host->resourceTypes().httpTypesResponse,
                                                std::make_unique<HostResponse>(StatusCode { 200 },
                                                                               std::move(*data),
                                                                               std::move(body->body),
                                                                               _environment,
                                                                               std::move(charge)));
        if (!own)
            return std::unexpected { own.error() }; // uncovered(store-refused-own)
        return Result { std::move(*own), std::move(body->result) };
    });
}

typed::HostResult<ConsumedStreams> HostHttpTypes::responseConsumeBody(
    typed::HostCall& call,
    typed::Own<types::IResponse> thisParameter,
    typed::PassedFuture<BodyResult> res) noexcept
{
    return guarded([&]() -> typed::HostResult<ConsumedStreams> {
        auto released =
            call.release<types::IResponse>(_host->resourceTypes().httpTypesResponse, thisParameter);
        if (!released)
            return std::unexpected { released.error() }; // uncovered(own-argument-held)
        return consumed(call, dynamic_cast<HostResponse&>(**released).takeBody(), res);
    });
}

typed::HostResult<std::shared_ptr<FieldsData>> HostHttpTypes::releasedHeaders(
    typed::HostCall& call, typed::Own<types::IFields>& headers) const
{
    auto released = call.release<types::IFields>(_environment.fieldsType, headers);
    if (!released)
        return std::unexpected { released.error() }; // uncovered(own-argument-held)
    return dynamic_cast<HostFields const&>(**released).data();
}

typed::HostResult<HostHttpTypes::AdoptedBody> HostHttpTypes::adoptedBody(
    typed::HostCall& call,
    std::optional<typed::PassedStream<uint8_t>> const& contents,
    typed::PassedFuture<TrailersResult> const& trailers)
{
    auto& store = call.context().store();
    auto stream = std::optional<component::api::HostStream<uint8_t>> {};
    if (contents)
    {
        auto adopted = component::api::HostStream<uint8_t>::adopt(store, contents->value());
        if (!adopted)
            // uncovered-begin(store-refused-end)
            return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
        // uncovered-end(store-refused-end)
        stream = std::move(*adopted);
    }
    auto future = component::api::HostFuture<TrailersResult>::adopt(store, trailers.value());
    if (!future)
        // uncovered-begin(store-refused-end)
        return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
    // uncovered-end(store-refused-end)
    auto state = std::make_shared<BodyResultState>();
    auto result = bodyResultFuture(store, state);
    if (!result)
        // uncovered-begin(store-refused-end)
        return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
    // uncovered-end(store-refused-end)
    return AdoptedBody { .body = GuestBody { .contents = std::move(stream),
                                             .trailers = std::move(*future),
                                             .result = PendingBodyResult { std::move(state) } },
                         .result = std::move(*result) };
}

typed::HostResult<ConsumedStreams> HostHttpTypes::consumed(typed::HostCall& call,
                                                           MessageBody body,
                                                           typed::PassedFuture<BodyResult> const& res)
{
    // The own is gone with its first consume-body: a body is consumed once.
    Require(!std::holds_alternative<ConsumedBody>(body));
    auto streams = consumeBody(call.context().store(),
                               _host->services().loop,
                               std::move(body),
                               res,
                               _environment.fields(),
                               _host->limits().maxReadChunk,
                               call.state<WasiContext>().streamBytes());
    if (!streams)
        // uncovered-begin(store-refused-end)
        return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
    // uncovered-end(store-refused-end)
    return std::move(*streams);
}

namespace
{
    /// The client options of @p http: its limits are the host's (D5).
    [[nodiscard]] core::http::HttpClientOptions clientOptionsOf(WasiHttpServices const& http)
    {
        auto options = http.client;
        options.limits = http.limits;
        return options;
    }
} // namespace

WasiHttp::WasiHttp(WasiHost const& host, WasiHttpServices http):
    _host { &host },
    _http { http },
    _environment { HostHttpTypes { host, http }.environment() },
    _client { std::make_shared<HostClient>(
        host,
        _environment,
        ClientServices { .connector = http.connector, .tls = http.tls, .options = clientOptionsOf(http) }) }
{
}

std::expected<void, component::api::LinkerError> WasiHttp::define(component::api::Linker& linker) const
{
    return types::define(linker,
                         _host->resourceTypes(),
                         std::make_shared<HostHttpTypes>(*_host, _http),
                         _host->services().recorder)
        .and_then([&] {
            return generated::http::client::define(
                linker, _host->resourceTypes(), _client, _host->services().recorder);
        });
}

std::expected<void, component::api::LinkerError> WasiHttp::defineForwardingHandler(
    component::api::Linker& linker) const
{
    return generated::http::handler::define(linker,
                                            _host->resourceTypes(),
                                            std::make_shared<ForwardingHandler>(_client),
                                            _host->services().recorder);
}

} // namespace isoline::wasi::http
