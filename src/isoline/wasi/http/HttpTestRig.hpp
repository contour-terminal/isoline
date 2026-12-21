// SPDX-License-Identifier: Apache-2.0
#pragma once
// The wasi:http host's unit-test rig (P14b Tasks 11-12): a store (a WASI 0.2.9 guest's, which imports no
// wasi:http) to call the host's objects in, the HostHttpTypes over its WasiHost, and helpers that turn the
// owns the host hands out back into the objects behind them.

#include <core/net/IConnector.hpp>
#include <core/net/NetError.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

namespace isoline::wasi::http::testing
{

/// @p text's bytes as a field value.
[[nodiscard]] inline FieldValue bytesOf(std::string_view text)
{
    return FieldValue { text.begin(), text.end() };
}

/// @p value's bytes as text.
[[nodiscard]] inline std::string textOf(FieldValue const& value)
{
    return std::string { value.begin(), value.end() };
}

/// A guest that imports wasi:http/types' four resources and nothing else: the store's instantiation of it is
/// what lets the store hold the host's objects of those types.
constexpr auto HttpTypesGuest = std::string_view { R"((component
  (import "wasi:http/types@0.3.2" (instance $http
    (export "fields" (type (sub resource)))
    (export "request" (type (sub resource)))
    (export "request-options" (type (sub resource)))
    (export "response" (type (sub resource))))))
)" };

/// A connector that refuses every dial (PermissionDenied): the rig's network, which nothing here dials.
class RefusingConnector final: public core::net::IConnector
{
  public:
    [[nodiscard]] core::async::Task<core::net::SocketResult> connect(
        std::string /*host*/, std::uint16_t /*port*/, core::net::DialOptions /*options*/) override
    {
        co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::PermissionDenied) };
    }
};

/// A store, a host call in it, and the wasi:http types host over its WasiHost.
class HttpRig
{
  public:
    /// The rig; the fields are held to @p limits, the store's context to @p wasiLimits.
    explicit HttpRig(core::http::HttpLimits limits = {}, WasiLimits wasiLimits = {}):
        _host { _fixture.services(), WasiLimits {} },
        _http { _host, WasiHttpServices { .connector = _connector, .limits = limits } },
        _types { _host, WasiHttpServices { .connector = _connector, .limits = limits } }
    {
        namespace api = isoline::component::api;
        auto const component = _harness.load(isoline::wasi::testing::componentBytes(HttpTypesGuest));
        REQUIRE(_http.define(_linker).has_value());
        auto context = _fixture.run(WasiContext::create(_fixture.services(), Grants {}, wasiLimits, nullptr));
        REQUIRE(context.has_value());
        _store = std::make_unique<api::ComponentStore>(
            _harness.engine, _harness.allocator, api::ComponentConfig {}, std::move(*context));
        _instance.emplace(api::testing::instanceOf(_store->instantiate(component, _linker)));
        _context.emplace(*_store);
        _call.emplace(*_context);
    }

    /// The host call.
    [[nodiscard]] typed::HostCall& call() noexcept { return *_call; }

    /// The types host.
    [[nodiscard]] HostHttpTypes& types() noexcept { return _types; }

    /// The store.
    [[nodiscard]] component::api::ComponentStore& store() noexcept { return *_store; }

    /// The fixture.
    [[nodiscard]] isoline::wasi::testing::WasiFixture& fixture() noexcept { return _fixture; }

    /// The resource types.
    [[nodiscard]] generated::ResourceTypes const& resourceTypes() const noexcept
    {
        return _host.resourceTypes();
    }

    /// The object @p own names, of @p type (REQUIREd to be live).
    template <typename Object, typename Interface>
    [[nodiscard]] Object& objectOf(component::api::HostResourceType const& type,
                                   typed::Own<Interface> const& own)
    {
        auto* const object = _call->object<Interface>(type, own);
        REQUIRE(object != nullptr);
        auto* const concrete = dynamic_cast<Object*>(object);
        REQUIRE(concrete != nullptr);
        return *concrete;
    }

    /// The fields object @p own names.
    [[nodiscard]] HostFields& fieldsOf(typed::Own<generated::http::types::IFields> const& own)
    {
        return objectOf<HostFields>(resourceTypes().httpTypesFields, own);
    }

    /// A new mutable fields, adopted by the store.
    [[nodiscard]] typed::Own<generated::http::types::IFields> newFields()
    {
        auto made = _types.makeFields(*_call);
        REQUIRE(made.has_value());
        auto own = _call->adopt(resourceTypes().httpTypesFields, std::move(*made));
        REQUIRE(own.has_value());
        return std::move(*own);
    }

    /// A request of @p line with @p headers and @p options, adopted by the store.
    [[nodiscard]] typed::Own<generated::http::types::IRequest> newRequest(
        RequestLine line = {},
        std::shared_ptr<FieldsData> headers = std::make_shared<FieldsData>(),
        std::shared_ptr<OptionsData> options = nullptr)
    {
        auto own =
            _call->adopt<generated::http::types::IRequest>(resourceTypes().httpTypesRequest,
                                                           std::make_unique<HostRequest>(std::move(line),
                                                                                         std::move(headers),
                                                                                         std::move(options),
                                                                                         ConsumedBody {},
                                                                                         _types.environment(),
                                                                                         HostBytesCharge {}));
        REQUIRE(own.has_value());
        return std::move(*own);
    }

    /// A response of @p status with @p headers, adopted by the store.
    [[nodiscard]] typed::Own<generated::http::types::IResponse> newResponse(
        StatusCode status = 200, std::shared_ptr<FieldsData> headers = std::make_shared<FieldsData>())
    {
        auto own = _call->adopt<generated::http::types::IResponse>(
            resourceTypes().httpTypesResponse,
            std::make_unique<HostResponse>(
                status, std::move(headers), ConsumedBody {}, _types.environment(), HostBytesCharge {}));
        REQUIRE(own.has_value());
        return std::move(*own);
    }

    /// Drops @p own as the guest would: the store destroys its object.
    template <typename Interface>
    void drop(component::api::HostResourceType const& type, typed::Own<Interface>& own)
    {
        auto released = _call->release(type, own);
        REQUIRE(released.has_value());
    }

  private:
    isoline::wasi::testing::WasiFixture _fixture;
    component::api::testing::ApiHarness _harness;
    RefusingConnector _connector;
    WasiHost _host;
    WasiHttp _http;
    HostHttpTypes _types;
    component::api::Linker _linker { component::api::ComponentConfig {} };
    std::unique_ptr<component::api::ComponentStore> _store;
    std::optional<component::api::ComponentInstance> _instance;
    std::optional<component::api::HostComponentContext> _context;
    std::optional<typed::HostCall> _call;
};

} // namespace isoline::wasi::http::testing
