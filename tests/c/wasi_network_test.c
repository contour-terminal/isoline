/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wasi.h's network from C (plan P17b Task 12): network and lookup rules, the TLS trust key, and wasi:http's
 * client defined on a linker.
 */
#include <stddef.h>
#include <stdint.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "wasi_network"
#define C_TEST_CASES(X)     \
    X(rulesParsedOrRefused) \
    X(tlsTrustNoneAccepted) \
    X(httpDefinedOnALinker) \
    X(nullArgumentsRefused)
#include "IsolineCTest.h"

static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = error == NULL ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

ISOLINE_TEST_CASE(rulesParsedOrRefused)
{
    isoline_wasi_options_t* options = NULL;
    isoline_wasi_host_t* host = NULL;
    REQUIRE(isoline_wasi_options_new(&options) == NULL);
    CHECK(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_CONNECT, "10.0.0.0/8:80-443", 17)
          == NULL);
    CHECK(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_BIND, "[::1]:8080", 10) == NULL);
    CHECK(
        c_test_code_of(isoline_wasi_options_add_network_rule(options, ISOLINE_NETWORK_LISTEN, "nonsense", 8))
        == ISOLINE_ERROR_NETWORK_RULE);
    CHECK(c_test_code_of(isoline_wasi_options_add_network_rule(options, 7, "*:*", 3))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_wasi_options_add_lookup(options, "*.example.org", 13) == NULL);
    CHECK(c_test_code_of(isoline_wasi_options_add_lookup(options, "a..b", 4)) == ISOLINE_ERROR_NETWORK_RULE);
    CHECK(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_NONE, NULL, 0) == NULL);
    CHECK(isoline_wasi_host_new(options, &host) == NULL);
    isoline_wasi_host_delete(host);
    isoline_wasi_options_delete(options);
}

ISOLINE_TEST_CASE(tlsTrustNoneAccepted)
{
    isoline_wasi_options_t* options = NULL;
    REQUIRE(isoline_wasi_options_new(&options) == NULL);
    CHECK(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_NONE, NULL, 0) == NULL);
    CHECK(c_test_code_of(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_FILE, NULL, 0))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_options_set_tls_trust(options, 9, NULL, 0))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_wasi_options_delete(options);
}

ISOLINE_TEST_CASE(httpDefinedOnALinker)
{
    isoline_wasi_options_t* options = NULL;
    isoline_wasi_host_t* host = NULL;
    isoline_component_linker_t* linker = NULL;
    REQUIRE(isoline_wasi_options_new(&options) == NULL);
    REQUIRE(isoline_wasi_options_set_tls_trust(options, ISOLINE_TLS_TRUST_NONE, NULL, 0) == NULL);
    REQUIRE(isoline_wasi_host_new(options, &host) == NULL);
    REQUIRE(isoline_component_linker_new(NULL, &linker) == NULL);
    CHECK(isoline_wasi_host_define(host, linker) == NULL);
    CHECK(isoline_wasi_host_define_http(host, linker) == NULL);
    CHECK(c_test_code_of(isoline_wasi_host_define_http(host, linker)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_component_linker_delete(linker);
    isoline_wasi_host_delete(host);
    isoline_wasi_options_delete(options);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    CHECK(c_test_code_of(isoline_wasi_options_add_network_rule(NULL, ISOLINE_NETWORK_CONNECT, "*:*", 3))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_options_add_lookup(NULL, "*", 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_options_set_tls_trust(NULL, ISOLINE_TLS_TRUST_NONE, NULL, 0))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_wasi_host_define_http(NULL, NULL)) == ISOLINE_ERROR_INVALID_ARGUMENT);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
