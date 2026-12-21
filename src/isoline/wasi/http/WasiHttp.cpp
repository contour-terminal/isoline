// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/WasiHttp.hpp>

#include <utility>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/http/Guarded.hpp>

namespace isoline::wasi::http
{

namespace types = generated::http::types;

HostHttpTypes::HostHttpTypes(WasiHost const& host, WasiHttpServices http):
    _environment { .fieldsType = host.resourceTypes().httpTypesFields,
                   .requestOptionsType = host.resourceTypes().httpTypesRequestOptions,
                   .limits = FieldsLimits::of(http.limits) }
{
}

typed::HostResult<std::unique_ptr<types::IFields>> HostHttpTypes::makeFields(
    typed::HostCall& /*call*/) noexcept
{
    return guarded([&] {
        return typed::HostResult<std::unique_ptr<types::IFields>> { std::make_unique<HostFields>(
            std::make_shared<FieldsData>(), FieldsMutability::Mutable, _environment.fields()) };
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
        return call
            .adopt<types::IFields>(
                _environment.fieldsType,
                std::make_unique<HostFields>(std::make_shared<FieldsData>(std::move(*data)),
                                             FieldsMutability::Mutable,
                                             _environment.fields()))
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

typed::HostResult<std::tuple<typed::Own<types::IRequest>,
                             component::api::HostFuture<std::expected<typed::Unit, ErrorCode>>>>
HostHttpTypes::requestNew(
    typed::HostCall& /*call*/,
    typed::Own<types::IFields> /*headers*/,
    std::optional<typed::PassedStream<uint8_t>> /*contents*/,
    typed::PassedFuture<std::expected<std::optional<typed::Own<types::IFields>>, ErrorCode>> /*trailers*/,
    std::optional<typed::Own<types::IRequestOptions>> /*options*/) noexcept
{
    return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
}

typed::HostResult<std::tuple<
    component::api::HostStream<uint8_t>,
    component::api::HostFuture<std::expected<std::optional<typed::Own<types::IFields>>, ErrorCode>>>>
HostHttpTypes::requestConsumeBody(typed::HostCall& /*call*/,
                                  typed::Own<types::IRequest> /*thisParameter*/,
                                  typed::PassedFuture<std::expected<typed::Unit, ErrorCode>> /*res*/) noexcept
{
    return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
}

typed::HostResult<std::tuple<typed::Own<types::IResponse>,
                             component::api::HostFuture<std::expected<typed::Unit, ErrorCode>>>>
HostHttpTypes::responseNew(typed::HostCall& /*call*/,
                           typed::Own<types::IFields> /*headers*/,
                           std::optional<typed::PassedStream<uint8_t>> /*contents*/,
                           typed::PassedFuture<std::expected<std::optional<typed::Own<types::IFields>>,
                                                             ErrorCode>> /*trailers*/) noexcept
{
    return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
}

typed::HostResult<std::tuple<
    component::api::HostStream<uint8_t>,
    component::api::HostFuture<std::expected<std::optional<typed::Own<types::IFields>>, ErrorCode>>>>
HostHttpTypes::responseConsumeBody(
    typed::HostCall& /*call*/,
    typed::Own<types::IResponse> /*thisParameter*/,
    typed::PassedFuture<std::expected<typed::Unit, ErrorCode>> /*res*/) noexcept
{
    return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
}

WasiHttp::WasiHttp(WasiHost const& host, WasiHttpServices http): _host { &host }, _http { http }
{
}

std::expected<void, component::api::LinkerError> WasiHttp::define(component::api::Linker& linker) const
{
    return types::define(linker,
                         _host->resourceTypes(),
                         std::make_shared<HostHttpTypes>(*_host, _http),
                         _host->services().recorder);
}

} // namespace isoline::wasi::http
