// SPDX-License-Identifier: Apache-2.0
//
// wasi.h's network (plan P17b Task 12): the host's allow-list from C, its lookups, the TLS trust key, and
// wasi:http's client defined over the host's loop and policed resolver, against a loopback server.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>

#include <isoline/c/detail/Wasi.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/wasi/http/ErrorMapping.hpp>
#include <isoline/wasi/http/HostClient.hpp>
#include <isoline/wasi/http/testing/HttpClientGuest.hpp>

#ifndef _WIN32
    #include <sys/socket.h>

    #include <unistd.h>

    #include <arpa/inet.h>
    #include <netinet/in.h>
#endif

namespace
{

constexpr auto Second = uint64_t { 1'000'000'000 };

/// The code of @p error, which is freed; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = error == nullptr ? isoline_error_code_t { 0 } : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

#ifndef _WIN32
/// What the guest's post answers when its destination is refused by the host's policy (#460).
auto prohibited() -> uint32_t
{
    using isoline::wasi::http::ErrorCode;
    return isoline::wasi::http::testing::HttpErrorBit
           | static_cast<uint32_t>(isoline::wasi::http::caseIndexOf<ErrorCode>("destination-IP-prohibited"));
}

/// A loopback HTTP server on a thread of its own: it answers each connection it accepts with 200 and an empty
/// body, until it is gone.
class LoopbackServer
{
  public:
    LoopbackServer(): _socket { ::socket(AF_INET, SOCK_STREAM, 0) }
    {
        REQUIRE(_socket >= 0);
        auto address = sockaddr_in {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE(::bind(_socket, reinterpret_cast<sockaddr const*>(&address), sizeof address) == 0);
        REQUIRE(::listen(_socket, 4) == 0);
        auto length = socklen_t { sizeof address };
        REQUIRE(::getsockname(_socket, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        _port = ntohs(address.sin_port);
        _thread = std::thread { [this] { serve(); } };
    }
    LoopbackServer(LoopbackServer const&) = delete;
    LoopbackServer(LoopbackServer&&) = delete;
    LoopbackServer& operator=(LoopbackServer const&) = delete;
    LoopbackServer& operator=(LoopbackServer&&) = delete;
    ~LoopbackServer()
    {
        ::shutdown(_socket, SHUT_RDWR);
        ::close(_socket);
        _thread.join();
    }

    [[nodiscard]] auto port() const noexcept -> uint16_t { return _port; }
    [[nodiscard]] auto accepts() const noexcept -> int { return _accepts.load(); }

  private:
    void serve()
    {
        while (true)
        {
            auto const connection = ::accept(_socket, nullptr, nullptr);
            if (connection < 0)
                return;
            ++_accepts;
            // The request's head and its chunked body, up to the terminating chunk.
            auto request = std::string {};
            auto buffer = std::array<char, 4096> {};
            while (!request.contains("\r\n0\r\n\r\n"))
            {
                auto const got = ::recv(connection, buffer.data(), buffer.size(), 0);
                if (got <= 0)
                    break;
                request.append(buffer.data(), static_cast<std::size_t>(got));
            }
            constexpr auto Reply =
                std::string_view { "HTTP/1.1 200 OK\r\ncontent-length: 0\r\nconnection: close\r\n\r\n" };
            std::ignore = ::send(connection, Reply.data(), Reply.size(), 0);
            ::close(connection);
        }
    }

    int _socket;
    uint16_t _port = 0;
    std::atomic<int> _accepts { 0 };
    std::thread _thread;
};
#endif

/// HttpClientGuest in a WASI store of a host of @p options, wasi:http defined.
struct HttpRig
{
    explicit HttpRig(isoline_wasi_options_t const* options): engine { wasm_engine_new() }
    {
        REQUIRE(isoline_component_options_new(&features) == nullptr);
        for (auto const feature: { ISOLINE_COMPONENT_FEATURE_ASYNC,
                                   ISOLINE_COMPONENT_FEATURE_MAP,
                                   ISOLINE_COMPONENT_FEATURE_IMPLEMENTS,
                                   ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS,
                                   ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC,
                                   ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT })
            REQUIRE(isoline_component_options_set_feature(features, feature, ISOLINE_FEATURE_ENABLED)
                    == nullptr);
        auto const bytes = isoline::component::runtime::testing::componentOfText(
            isoline::wasi::http::testing::HttpClientGuest);
        REQUIRE(
            isoline_component_new(
                engine, features, reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), &component)
            == nullptr);
        REQUIRE(isoline_wasi_host_new(options, &host) == nullptr);
        REQUIRE(isoline_component_linker_new(features, &linker) == nullptr);
        REQUIRE(isoline_wasi_host_define(host, linker) == nullptr);
        REQUIRE(isoline_wasi_host_define_http(host, linker) == nullptr);
        REQUIRE(isoline_component_store_new_wasi(engine, nullptr, host, nullptr, &store) == nullptr);
        REQUIRE(isoline_component_instantiate(store, component, linker, &instance) == nullptr);
        REQUIRE(isoline_component_instance_func(instance, "post", 4, &post) == nullptr);
    }
    HttpRig(HttpRig const&) = delete;
    HttpRig(HttpRig&&) = delete;
    HttpRig& operator=(HttpRig const&) = delete;
    HttpRig& operator=(HttpRig&&) = delete;
    ~HttpRig()
    {
        isoline_component_func_delete(post);
        isoline_component_instance_delete(instance);
        isoline_component_store_delete(store);
        isoline_component_linker_delete(linker);
        isoline_wasi_host_delete(host);
        isoline_component_delete(component);
        isoline_component_options_delete(features);
        wasm_engine_delete(engine);
    }

    /// The guest's post of @p total bytes to @p authority: the response's status, or HttpErrorBit | the
    /// error.
    [[nodiscard]] auto send(std::string const& authority, uint32_t total) const -> uint32_t
    {
        auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
        REQUIRE(isoline_component_func_arguments(post, &builder) == nullptr);
        REQUIRE(isoline_component_value_builder_string(builder, authority.data(), authority.size())
                == nullptr);
        REQUIRE(isoline_component_value_builder_scalar(builder, total) == nullptr);
        auto* arguments = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_component_value_builder_finish(builder, &arguments) == nullptr);
        isoline_component_value_builder_delete(builder);
        auto* call = static_cast<isoline_call_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        REQUIRE(isoline_component_func_call_async(post, arguments, &call, &trap) == nullptr);
        isoline_component_values_delete(arguments);
        auto outcome = isoline_run_outcome_t {};
        REQUIRE(isoline_wasi_host_run_until(host, store, call, 10 * Second, &outcome) == nullptr);
        REQUIRE(outcome == ISOLINE_RUN_DONE);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        REQUIRE(isoline_call_take_results(call, &results, &trap) == nullptr);
        auto root = isoline_component_value_t {};
        REQUIRE(isoline_component_values_root(results, 0, &root) == nullptr);
        auto const value = static_cast<uint32_t>(isoline_component_value_scalar_bits(results, root));
        isoline_component_values_delete(results);
        isoline_call_delete(call);
        return value;
    }

    wasm_engine_t* engine;
    isoline_component_options_t* features = nullptr;
    isoline_component_t* component = nullptr;
    isoline_wasi_host_t* host = nullptr;
    isoline_component_linker_t* linker = nullptr;
    isoline_component_store_t* store = nullptr;
    isoline_component_instance_t* instance = nullptr;
    isoline_component_func_t* post = nullptr;
};

/// New options; with TLS trust none, so that no build reads a trust store.
auto newOptions() -> isoline_wasi_options_t*
{
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    REQUIRE(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_NONE, nullptr, 0) == nullptr);
    return options;
}

} // namespace

#ifndef _WIN32
TEST_CASE("wasiNetwork.denyByDefault", "[c-api][wasi]")
{
    auto server = LoopbackServer {};
    auto* options = newOptions();
    auto rig = HttpRig { options };
    isoline_wasi_options_delete(options);
    CHECK(rig.send("127.0.0.1:" + std::to_string(server.port()), 10) == prohibited());
    CHECK(server.accepts() == 0);
}

TEST_CASE("wasiNetwork.httpClientToLoopbackServer", "[c-api][wasi]")
{
    auto server = LoopbackServer {};
    auto* options = newOptions();
    auto const rule = "127.0.0.1:" + std::to_string(server.port());
    REQUIRE(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_CONNECT, rule.data(), rule.size())
            == nullptr);
    auto rig = HttpRig { options };
    isoline_wasi_options_delete(options);
    CHECK(rig.send(rule, 10) == 200);
    CHECK(server.accepts() == 1);
}

TEST_CASE("wasiNetwork.ruleOperationIsExplicit", "[c-api][wasi]")
{
    auto server = LoopbackServer {};
    auto* options = newOptions();
    // Every address and port, but to bind and listen: a connect is still refused.
    REQUIRE(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_BIND, "*:*", 3) == nullptr);
    REQUIRE(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_LISTEN, "*:*", 3) == nullptr);
    auto rig = HttpRig { options };
    isoline_wasi_options_delete(options);
    CHECK(rig.send("127.0.0.1:" + std::to_string(server.port()), 10) == prohibited());
    CHECK(server.accepts() == 0);
}
#endif

TEST_CASE("wasiNetwork.badRuleIsNetworkRule", "[c-api][wasi]")
{
    auto* options = newOptions();
    CHECK(codeOf(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_CONNECT, "nonsense", 8))
          == ISOLINE_ERROR_NETWORK_RULE);
    CHECK(
        codeOf(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_CONNECT, "10.0.0.0/33:80", 14))
        == ISOLINE_ERROR_NETWORK_RULE);
    CHECK(codeOf(isoline_wasi_options_add_network_rule(options, 3, "*:*", 3))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_options_add_lookup(options, "a..b", 4)) == ISOLINE_ERROR_NETWORK_RULE);
    CHECK(options->rules.empty());
    CHECK(options->lookups.empty());
    CHECK(codeOf(isoline_wasi_options_add_network_rule(
              options, ISOLINE_NETWORK_CONNECT, "10.0.0.0/8:80-443", 17))
          == 0);
    CHECK(options->rules.size() == 1);
    isoline_wasi_options_delete(options);
}

TEST_CASE("wasiNetwork.lookupRuleIdna", "[c-api][wasi]")
{
    auto* options = newOptions();
    CHECK(isoline::c::detail::networkPolicyOf(*options).permitsLookup("xn--bcher-kva.example") == false);
    auto const name = std::string_view { "b\xc3\xbc"
                                         "cher.example" };
    REQUIRE(isoline_wasi_options_add_lookup(options, name.data(), name.size()) == nullptr);
    REQUIRE(isoline_wasi_options_add_lookup(options, "*.example.org", 13) == nullptr);
    auto const policy = isoline::c::detail::networkPolicyOf(*options);
    CHECK(policy.permitsLookup("xn--bcher-kva.example"));
    CHECK(policy.permitsLookup("api.example.org"));
    CHECK_FALSE(policy.permitsLookup("example.net"));
    isoline_wasi_options_delete(options);
}

TEST_CASE("wasiNetwork.tlsTrust", "[c-api][wasi]")
{
    auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
    REQUIRE(isoline_wasi_options_new(&options) == nullptr);
    CHECK(options->tlsTrust == ISOLINE_TLS_TRUST_SYSTEM);
    CHECK(codeOf(isoline_wasi_options_set_tls_trust(options, 3, nullptr, 0))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_FILE, nullptr, 0))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_NONE, nullptr, 0)) == 0);
    auto const file = std::string_view { "/isoline-c-wasi-test/no-such-bundle.pem" };
    if (isoline::wasi::http::hasTls())
    {
        // A bundle that cannot be read is refused when the host is made: never an unverified context.
        REQUIRE(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_FILE, file.data(), file.size())
                == nullptr);
        auto* host = static_cast<isoline_wasi_host_t*>(nullptr);
        CHECK(codeOf(isoline_wasi_host_new(options, &host)) == ISOLINE_ERROR_WASI_SETUP);
        CHECK(host == nullptr);
    }
    else
    {
        // A build without TLS has nothing to trust with.
        CHECK(codeOf(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_SYSTEM, nullptr, 0))
              == ISOLINE_ERROR_WASI_SETUP);
        CHECK(codeOf(isoline_wasi_options_set_tls_trust(
                  options, ISOLINE_TLS_TRUST_FILE, file.data(), file.size()))
              == ISOLINE_ERROR_WASI_SETUP);
        CHECK(options->tlsTrust == ISOLINE_TLS_TRUST_NONE);
    }
    isoline_wasi_options_delete(options);
}

TEST_CASE("wasiNetwork.defineHttpTwiceRefused", "[c-api][wasi]")
{
    auto* options = newOptions();
    auto* host = static_cast<isoline_wasi_host_t*>(nullptr);
    REQUIRE(isoline_wasi_host_new(options, &host) == nullptr);
    auto* linker = static_cast<isoline_component_linker_t*>(nullptr);
    REQUIRE(isoline_component_linker_new(nullptr, &linker) == nullptr);
    CHECK(isoline_wasi_host_define_http(host, linker) == nullptr);
    CHECK(codeOf(isoline_wasi_host_define_http(host, linker)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_host_define_http(nullptr, linker)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_options_add_lookup(nullptr, "a", 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_wasi_options_add_network_rule(nullptr, ISOLINE_NETWORK_CONNECT, "*:*", 3))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_component_linker_delete(linker);
    isoline_wasi_host_delete(host);
    isoline_wasi_options_delete(options);
}
