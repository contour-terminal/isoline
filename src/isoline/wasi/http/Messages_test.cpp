// SPDX-License-Identifier: Apache-2.0
// wasi:http's requests, responses and request options (P14b Task 11, D5, D7), and the error rows.

#include <core/async/Task.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/testing/TestLoop.hpp>
#include <core/platform/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cctype>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include <isoline/wasi/HostBytes.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/http/ErrorMapping.hpp>
#include <isoline/wasi/http/HostMessages.hpp>
#include <isoline/wasi/http/HttpTestRig.hpp>

using namespace isoline::wasi::http;
using isoline::wasi::http::testing::bytesOf;
using isoline::wasi::http::testing::HttpRig;
using isoline::wasi::http::testing::textOf;
namespace types = isoline::wasi::generated::http::types;

namespace
{

/// Whether a request setter accepted.
[[nodiscard]] bool accepted(typed::HostResult<std::expected<typed::Unit, typed::Unit>> const& result)
{
    REQUIRE(result.has_value());
    return result->has_value();
}

/// The `other` method @p token.
[[nodiscard]] Method otherMethod(std::string token)
{
    return Method { std::in_place_index<std::variant_size_v<Method> - 1>,
                    std::variant_alternative_t<std::variant_size_v<Method> - 1, Method> {
                        .value = std::move(token) } };
}

/// The request object @p own names.
[[nodiscard]] HostRequest& requestOf(HttpRig& rig, typed::Own<types::IRequest> const& own)
{
    return rig.objectOf<HostRequest>(rig.resourceTypes().httpTypesRequest, own);
}

/// The request-options object @p own names.
[[nodiscard]] HostRequestOptions& optionsOf(HttpRig& rig, typed::Own<types::IRequestOptions> const& own)
{
    return rig.objectOf<HostRequestOptions>(rig.resourceTypes().httpTypesRequestOptions, own);
}

/// The ErrorCode case @p Index, its payload defaulted.
template <std::size_t... Index>
[[nodiscard]] std::array<ErrorCode, sizeof...(Index)> everyCase(std::index_sequence<Index...> /*cases*/)
{
    return { ErrorCode { std::in_place_index<Index> }... };
}

/// An HttpError of @p code, no payload.
[[nodiscard]] core::http::HttpError httpErrorWith(core::http::HttpErrorCode code)
{
    auto error = core::http::HttpError {};
    error.code = code;
    return error;
}

} // namespace

TEST_CASE("Messages.methodVariantRows")
{
    // Each row's token is its case's label in upper case.
    for (auto const index: std::views::iota(std::size_t { 0 }, MethodRows.size()))
    {
        auto const method = [&] {
            auto cases = std::array<Method, MethodRows.size()> {};
            [&]<std::size_t... I>(std::index_sequence<I...>) {
                ((cases.at(I) = Method { std::in_place_index<I> }), ...);
            }(std::make_index_sequence<MethodRows.size()> {});
            return cases.at(index);
        }();
        auto const label = std::visit(
            [](auto const& alternative) { return std::remove_cvref_t<decltype(alternative)>::Label; },
            method);
        auto upper = std::string { label };
        for (auto& character: upper)
            character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
        CHECK(methodToken(method) == upper);
    }
    auto rig = HttpRig {};
    auto own = rig.newRequest();
    auto& request = requestOf(rig, own);
    auto const get = request.getMethod(rig.call());
    REQUIRE(get.has_value());
    CHECK(methodToken(*get) == "GET");
    CHECK(accepted(request.setMethod(rig.call(), otherMethod("PURGE"))));
    auto const purge = request.getMethod(rig.call());
    REQUIRE(purge.has_value());
    CHECK(purge->index() == std::variant_size_v<Method> - 1);
    CHECK(methodToken(*purge) == "PURGE");
    CHECK_FALSE(accepted(request.setMethod(rig.call(), otherMethod("GE T"))));
    CHECK_FALSE(accepted(request.setMethod(rig.call(), otherMethod(""))));
    CHECK(methodToken(request.getMethod(rig.call()).value()) == "PURGE");
}

TEST_CASE("Messages.otherSchemeKept")
{
    auto rig = HttpRig {};
    auto own = rig.newRequest();
    auto& request = requestOf(rig, own);
    CHECK(request.getScheme(rig.call()).value() == std::nullopt);
    constexpr auto Other = std::variant_size_v<Scheme> - 1;
    auto const ftp =
        Scheme { std::in_place_index<Other>, std::variant_alternative_t<Other, Scheme> { .value = "ftp" } };
    CHECK(accepted(request.setScheme(rig.call(), ftp)));
    auto const scheme = request.getScheme(rig.call());
    REQUIRE(scheme.has_value());
    REQUIRE(scheme->has_value());
    CHECK(**scheme == ftp);
    auto const bad =
        Scheme { std::in_place_index<Other>, std::variant_alternative_t<Other, Scheme> { .value = "1tp" } };
    CHECK_FALSE(accepted(request.setScheme(rig.call(), bad)));
    auto const plus = Scheme { std::in_place_index<Other>,
                               std::variant_alternative_t<Other, Scheme> { .value = "a+b.c-d" } };
    CHECK(accepted(request.setScheme(rig.call(), plus)));
    CHECK(accepted(request.setScheme(rig.call(), Scheme { std::in_place_index<1> })));
    CHECK(accepted(request.setScheme(rig.call(), std::nullopt)));
}

TEST_CASE("Messages.asciiAuthorityOnly")
{
    auto rig = HttpRig {};
    auto own = rig.newRequest();
    auto& request = requestOf(rig, own);
    CHECK_FALSE(accepted(request.setAuthority(rig.call(), "bücher.example")));
    CHECK(accepted(request.setAuthority(rig.call(), "xn--bcher-kva.example:80")));
    CHECK(request.getAuthority(rig.call()).value() == "xn--bcher-kva.example:80");
    for (auto const* good: { "localhost", "127.0.0.1:8080", "[::1]:443", "user:pw@host", "a.test.", "h:" })
    {
        INFO(good);
        CHECK(accepted(request.setAuthority(rig.call(), good)));
    }
    for (auto const* good: { "[v1.fe80::a]:80", "a%41b", "user%20name@host" })
    {
        INFO(good);
        CHECK(accepted(request.setAuthority(rig.call(), good)));
    }
    for (auto const* bad:
         { "", "a b", "host:70000", "host:8x", "[::1", "[zz]", "a/b", "a?b", "[]", "a%4", "a%zz" })
    {
        INFO(bad);
        CHECK_FALSE(accepted(request.setAuthority(rig.call(), bad)));
    }
    CHECK(accepted(request.setPathWithQuery(rig.call(), "/a?b")));
    CHECK(request.getPathWithQuery(rig.call()).value() == "/a?b");
    CHECK_FALSE(accepted(request.setPathWithQuery(rig.call(), "/a b")));
    CHECK_FALSE(accepted(request.setPathWithQuery(rig.call(), "http://x/")));
    CHECK(accepted(request.setPathWithQuery(rig.call(), std::nullopt)));
    // An empty path is `/` (WebAssembly/WASI#780; the pinned suite's http-request and http-client-path).
    CHECK(accepted(request.setPathWithQuery(rig.call(), "")));
    CHECK(request.getPathWithQuery(rig.call()).value() == "/");
}

// A path with query is RFC 3986's: an absolute path or a query alone, of pchar, `/`, `?`, and raw UTF-8, as
// the pinned suite's http-request holds it (wasmtime's); it is sent percent-encoded where it must be
// (wireTargetOf()).
TEST_CASE("Messages.pathWithQueryOfRfc3986")
{
    auto rig = HttpRig {};
    auto own = rig.newRequest();
    auto& request = requestOf(rig, own);
    for (auto const* good:
         { "/", "/a/b/c", "/a/../../bar", "/?foo", "?foo", "//hi", "/%", "/\xc3\xa9", "/a:b@c!$&'()*+,;=" })
    {
        INFO(good);
        CHECK(accepted(request.setPathWithQuery(rig.call(), good)));
        CHECK(request.getPathWithQuery(rig.call()).value() == good);
    }
    for (auto const* bad: { "a/b/c", "../..", "http://example.com", "/ ", "/<", "/>", "/`", "/\x01" })
    {
        INFO(bad);
        CHECK_FALSE(accepted(request.setPathWithQuery(rig.call(), bad)));
    }
    CHECK(wireTargetOf(std::nullopt) == "/");
    CHECK(wireTargetOf("") == "/");
    CHECK(wireTargetOf("?foo") == "/?foo");
    CHECK(wireTargetOf("/%") == "/%25");
    CHECK(wireTargetOf("/a%20b") == "/a%20b");
    CHECK(wireTargetOf("/\xc3\xa9") == "/%C3%A9");
}

// `other("http")` and `other("https")` are HTTP and HTTPS (WebAssembly/wasi-http#194), as the pinned suite's
// http-request holds it; another spelling's case is kept.
TEST_CASE("Messages.otherHttpSchemeNormalized")
{
    auto rig = HttpRig {};
    auto own = rig.newRequest();
    auto& request = requestOf(rig, own);
    constexpr auto Other = std::variant_size_v<Scheme> - 1;
    auto const other = [](std::string text) {
        return Scheme { std::in_place_index<Other>,
                        std::variant_alternative_t<Other, Scheme> { .value = std::move(text) } };
    };
    CHECK(accepted(request.setScheme(rig.call(), other("https"))));
    CHECK(request.getScheme(rig.call()).value() == Scheme { std::in_place_index<1> });
    CHECK(accepted(request.setScheme(rig.call(), other("http"))));
    CHECK(request.getScheme(rig.call()).value() == Scheme { std::in_place_index<0> });
    CHECK(accepted(request.setScheme(rig.call(), other("HTTPS"))));
    CHECK(request.getScheme(rig.call()).value() == other("HTTPS"));
}

TEST_CASE("Messages.statusRange")
{
    auto rig = HttpRig {};
    auto own = rig.newResponse();
    auto& response = rig.objectOf<HostResponse>(rig.resourceTypes().httpTypesResponse, own);
    CHECK(response.getStatusCode(rig.call()).value() == 200);
    CHECK_FALSE(accepted(response.setStatusCode(rig.call(), 99)));
    CHECK_FALSE(accepted(response.setStatusCode(rig.call(), 1000)));
    // RFC 9110 section 15: 1xx to 5xx, as the pinned suite's http-response holds it.
    for (auto const invalid: { 0, 42, 69, 600, 999, 65535 })
    {
        INFO(invalid);
        CHECK_FALSE(accepted(response.setStatusCode(rig.call(), static_cast<StatusCode>(invalid))));
    }
    CHECK(accepted(response.setStatusCode(rig.call(), 599)));
    CHECK(accepted(response.setStatusCode(rig.call(), 100)));
    CHECK(accepted(response.setStatusCode(rig.call(), 404)));
    CHECK(response.getStatusCode(rig.call()).value() == 404);
    auto headers = response.getHeaders(rig.call());
    REQUIRE(headers.has_value());
    CHECK(rig.fieldsOf(*headers).mutability() == FieldsMutability::Immutable);
}

TEST_CASE("Messages.childOutlivesParent")
{
    auto rig = HttpRig {};
    auto headers = std::make_shared<FieldsData>();
    headers->entries.push_back(FieldEntry { .name = "a", .value = bytesOf("1") });
    auto options = std::make_shared<OptionsData>();
    options->connect = 5;
    auto own = rig.newRequest({}, headers, options);
    auto childOptions = requestOf(rig, own).getOptions(rig.call());
    REQUIRE(childOptions.has_value());
    REQUIRE(childOptions->has_value());
    auto childHeaders = requestOf(rig, own).getHeaders(rig.call());
    REQUIRE(childHeaders.has_value());
    headers.reset();
    options.reset();
    rig.drop(rig.resourceTypes().httpTypesRequest, own);
    auto const values = rig.fieldsOf(*childHeaders).get(rig.call(), "a");
    REQUIRE(values.has_value());
    REQUIRE(values->size() == 1);
    CHECK(textOf(values->front()) == "1");
    CHECK(optionsOf(rig, **childOptions).getConnectTimeout(rig.call()).value() == 5);
    // A request without options has none to hand out.
    auto bare = rig.newRequest();
    auto const none = requestOf(rig, bare).getOptions(rig.call());
    REQUIRE(none.has_value());
    CHECK_FALSE(none->has_value());
}

TEST_CASE("Options.timeoutsRoundTrip")
{
    auto rig = HttpRig {};
    auto made = rig.types().makeRequestOptions(rig.call());
    REQUIRE(made.has_value());
    auto own = rig.call().adopt(rig.resourceTypes().httpTypesRequestOptions, std::move(*made));
    REQUIRE(own.has_value());
    auto& options = optionsOf(rig, *own);
    constexpr auto FiveSeconds = types::Duration { 5'000'000'000 };
    CHECK(options.getConnectTimeout(rig.call()).value() == std::nullopt);
    REQUIRE(options.setConnectTimeout(rig.call(), FiveSeconds).value().has_value());
    CHECK(options.getConnectTimeout(rig.call()).value() == FiveSeconds);
    // some(0) is kept as given (D7 makes it 1 ns at send).
    REQUIRE(options.setFirstByteTimeout(rig.call(), 0).value().has_value());
    CHECK(options.getFirstByteTimeout(rig.call()).value() == types::Duration { 0 });
    REQUIRE(options.setBetweenBytesTimeout(rig.call(), 7).value().has_value());
    CHECK(options.getBetweenBytesTimeout(rig.call()).value() == types::Duration { 7 });
    REQUIRE(options.setBetweenBytesTimeout(rig.call(), std::nullopt).value().has_value());
    CHECK(options.getBetweenBytesTimeout(rig.call()).value() == std::nullopt);
    // The request's child is immutable; a clone of it is not.
    auto request = rig.newRequest({}, std::make_shared<FieldsData>(), options.data());
    auto child = requestOf(rig, request).getOptions(rig.call());
    REQUIRE(child.has_value());
    REQUIRE(child->has_value());
    auto& immutable = optionsOf(rig, **child);
    auto const refused = immutable.setConnectTimeout(rig.call(), 1);
    REQUIRE(refused.has_value());
    REQUIRE_FALSE(refused->has_value());
    CHECK(refused->error().index() == caseIndexOf<RequestOptionsError>("immutable"));
    CHECK_FALSE(immutable.setFirstByteTimeout(rig.call(), 1).value().has_value());
    CHECK_FALSE(immutable.setBetweenBytesTimeout(rig.call(), 1).value().has_value());
    auto copy = immutable.clone(rig.call());
    REQUIRE(copy.has_value());
    CHECK(optionsOf(rig, *copy).setConnectTimeout(rig.call(), 1).value().has_value());
    CHECK(immutable.getConnectTimeout(rig.call()).value() == FiveSeconds);
}

TEST_CASE("HttpErrorRows.oneToOne")
{
    // Every HttpErrorCode below Last is exactly one error-code case, the one its row names, and back.
    auto seen = std::array<int, std::variant_size_v<ErrorCode>> {};
    for (auto const& row: HttpErrorRows)
    {
        INFO(row.to);
        auto const error = errorCodeOf(httpErrorWith(row.from));
        auto const label = std::visit(
            [](auto const& alternative) { return std::remove_cvref_t<decltype(alternative)>::Label; }, error);
        CHECK(label == row.to);
        ++seen.at(error.index());
        CHECK(httpErrorOf(error).code == row.from);
    }
    CHECK(std::ranges::all_of(seen, [](int count) { return count == 1; }));
    for (auto const& error: everyCase(std::make_index_sequence<std::variant_size_v<ErrorCode>> {}))
        CHECK(errorCodeOf(httpErrorOf(error)).index() == error.index());
    // The payloads travel both ways.
    auto bodySize = httpErrorWith(core::http::HttpErrorCode::RequestBodySize);
    bodySize.size = 3;
    auto const wit = errorCodeOf(bodySize);
    REQUIRE(wit.index() == caseIndexOf<ErrorCode>("HTTP-request-body-size"));
    CHECK(httpErrorOf(wit).size == 3);
    auto internal = httpErrorWith(core::http::HttpErrorCode::InternalError);
    internal.detail = "why";
    CHECK(httpErrorOf(errorCodeOf(internal)).detail == "why");
    auto alert = httpErrorWith(core::http::HttpErrorCode::TlsAlertReceived);
    alert.tls = core::net::TlsFailure { .kind = core::net::TlsFailureKind::AlertReceived,
                                        .alert = 40,
                                        .message = {} };
    CHECK(httpErrorOf(errorCodeOf(alert)).tls.value().alert == 40);
    CHECK(headerErrorOf(HeaderRefusal::Forbidden).index() == caseIndexOf<HeaderError>("forbidden"));
}

// `other` holding a token MethodRows names is that method (WebAssembly/wasi-http#194), as the pinned suite's
// http-request holds it; any other token, its case included, is kept.
TEST_CASE("Messages.otherMethodNormalized")
{
    auto rig = HttpRig {};
    auto own = rig.newRequest();
    auto& request = requestOf(rig, own);
    CHECK(accepted(request.setMethod(rig.call(), otherMethod("POST"))));
    CHECK(request.getMethod(rig.call()).value().index() == 2);
    CHECK(accepted(request.setMethod(rig.call(), otherMethod("get"))));
    CHECK(methodToken(request.getMethod(rig.call()).value()) == "get");
    CHECK(request.getMethod(rig.call()).value().index() == std::variant_size_v<Method> - 1);
}

TEST_CASE("Messages.requestLineHeldToTheBudget")
{
    // A request the guest made holds its start-line against the store's budget: a line past it is refused.
    auto wasiLimits = isoline::wasi::WasiLimits {};
    wasiLimits.maxHttpHostBytes = 4096;
    auto rig = HttpRig { {}, wasiLimits };
    auto request = HostRequest { RequestLine {},
                                 std::make_shared<FieldsData>(),
                                 nullptr,
                                 ConsumedBody {},
                                 rig.types().environment(),
                                 isoline::wasi::HostBytesCharge {
                                     rig.call().state<isoline::wasi::WasiContext>().httpBytes() } };
    CHECK(accepted(request.setAuthority(rig.call(), "short.example")));
    CHECK_FALSE(accepted(request.setAuthority(rig.call(), std::string(8192, 'a'))));
    CHECK(request.getAuthority(rig.call()).value() == "short.example");
}

TEST_CASE("HttpErrorRows.payloadsOfOptionalFieldSize")
{
    // HTTP-request-header-size carries a field-size payload only where the error names a field or a size.
    auto bare = errorCodeOf(httpErrorWith(core::http::HttpErrorCode::RequestHeaderSize));
    CHECK(httpErrorOf(bare).fieldName == std::nullopt);
    auto named = httpErrorWith(core::http::HttpErrorCode::RequestHeaderSize);
    named.fieldName = "x-long";
    named.size = 9000;
    auto const back = httpErrorOf(errorCodeOf(named));
    CHECK(back.fieldName == "x-long");
    CHECK(back.size == 9000);
    // A code past the rows is an internal error.
    auto const beyond =
        errorCodeOf(httpErrorWith(static_cast<core::http::HttpErrorCode>(HttpErrorRows.size())));
    CHECK(beyond.index() == caseIndexOf<ErrorCode>("internal-error"));
    // Every row names a case, as the static_assert holds them.
    CHECK(rowsNameCases<ErrorCode>(HttpErrorRows));
}

TEST_CASE("HttpRig.refusesEveryDial")
{
    auto connector = isoline::wasi::http::testing::RefusingConnector {};
    auto clock = core::platform::ManualClock {};
    auto loop = core::net::testing::TestLoop { clock };
    auto result = std::optional<core::net::SocketResult> {};
    loop.spawn([](core::net::IConnector* connector,
                  std::optional<core::net::SocketResult>* out) -> core::async::Task<void> {
        *out = co_await connector->connect("example.test", 80, {});
    }(&connector, &result));
    loop.drain();
    REQUIRE(result.has_value());
    REQUIRE_FALSE(result->has_value());
    CHECK(result->error().code == core::net::NetErrorCode::PermissionDenied);
}
