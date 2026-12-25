/* SPDX-License-Identifier: Apache-2.0 */
/* WIT host interfaces as a C program sees them, through the shared library (plan P17b, Task 4): an error in
 * the host's text positioned in that text, a use of an external package refused, an interface name the text
 * does not hold refused, hostile text (1 MiB nested 10^5 deep) refused by the WIT reader's caps without
 * recursion, and NULL arguments refused. The callbacks and resources are
 * src/isoline/c/ComponentInterface_test.cpp.
 *
 * Labelled memory and run under the build's cap (tests/c/CMakeLists.txt): it gives a length of 3 GiB over a
 * buffer of one byte. */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "interface"
#define C_TEST_CASES(X)        \
    X(witParseErrorPosition)   \
    X(externalUseRefused)      \
    X(unknownInterfaceRefused) \
    X(hostileWitBounded) X(hostileLengthRefused) X(positionOfOtherErrorsAbsent) X(nullArgumentsRefused)
#include "IsolineCTest.h"

/* The code of @p error, which it deletes; 0 for none. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = error == NULL ? 0 : isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* The interface @p name of @p wit: its error, the interface deleted. */
static isoline_error_t* c_test_interface(char const* wit, char const* name)
{
    isoline_component_interface_t* interface_ = NULL;
    isoline_error_t* const error =
        isoline_component_interface_new(wit, strlen(wit), name, strlen(name), &interface_);
    isoline_component_interface_delete(interface_);
    return error;
}

ISOLINE_TEST_CASE(witParseErrorPosition)
{
    /* The error is the host's own text's: line 2, column 9 ("func" is missing its colon's name). */
    char const* const wit = "package local:host;\n"
                            "interface api { add: func(a: u32) -> u32; }\n";
    uint32_t line = 0;
    uint32_t column = 0;
    isoline_error_t* error = c_test_interface("package local:host;\ninterfac api {}\n", "local:host/api");
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
    REQUIRE(isoline_error_source_position(error, &line, &column));
    CHECK(line == 2);
    CHECK(column == 1);
    isoline_error_delete(error);

    error = c_test_interface("package local:host;\ninterface api { add: func(a: u32) -> u32 }\n",
                             "local:host/api");
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
    REQUIRE(isoline_error_source_position(error, &line, &column));
    CHECK(line == 2);
    CHECK(column == 42);
    isoline_error_delete(error);

    error = c_test_interface(wit, "local:host/api");
    CHECK(error == NULL);
    isoline_error_delete(error);
}

ISOLINE_TEST_CASE(externalUseRefused)
{
    isoline_error_t* const error =
        c_test_interface("package local:host;\ninterface api { use wasi:io/streams@0.2.0.{input-stream}; }\n",
                         "local:host/api");
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
    CHECK(strstr(isoline_error_message(error), "wasi:io") != NULL);
    isoline_error_delete(error);
}

ISOLINE_TEST_CASE(unknownInterfaceRefused)
{
    isoline_error_t* const error =
        c_test_interface("package local:host;\ninterface api {}\n", "local:host/other");
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
    CHECK(strstr(isoline_error_message(error), "local:host/other") != NULL);
    isoline_error_delete(error);
}

ISOLINE_TEST_CASE(hostileWitBounded)
{
    /* type t = list<list<...<u32>...>>, 10^5 deep: about 1 MiB, refused past the reader's nesting cap. */
    size_t const depth = 100000;
    char const* const head = "package local:host;\ninterface api { type t = ";
    char const* const tail = "; }\n";
    size_t const size = strlen(head) + depth * 5 + 3 + depth + strlen(tail);
    char* const wit = (char*) malloc(size + 1);
    char* at = wit;
    size_t index = 0;
    REQUIRE(wit != NULL);
    memcpy(at, head, strlen(head));
    at += strlen(head);
    for (index = 0; index < depth; ++index, at += 5)
        memcpy(at, "list<", 5);
    memcpy(at, "u32", 3);
    at += 3;
    memset(at, '>', depth);
    at += depth;
    memcpy(at, tail, strlen(tail) + 1);
    {
        isoline_component_interface_t* interface_ = NULL;
        isoline_error_t* const error =
            isoline_component_interface_new(wit, size, "local:host/api", 14, &interface_);
        REQUIRE(error != NULL);
        CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
        CHECK(interface_ == NULL);
        isoline_error_delete(error);
    }
    free(wit);
}

ISOLINE_TEST_CASE(hostileLengthRefused)
{
    /* 3 GiB claimed over one byte: past the reader's source cap, refused before a byte is read. */
    static char const one[1] = { 'p' };
    isoline_component_interface_t* interface_ = NULL;
    isoline_error_t* const error = isoline_component_interface_new(
        one, sizeof(size_t) > 4 ? (size_t) 3 << 30U : SIZE_MAX, "local:host/api", 14, &interface_);
    REQUIRE(error != NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_WIT);
    CHECK(interface_ == NULL);
    isoline_error_delete(error);
}

ISOLINE_TEST_CASE(positionOfOtherErrorsAbsent)
{
    uint32_t line = 7;
    uint32_t column = 7;
    isoline_error_t* const error = isoline_error_new(ISOLINE_ERROR_EMBEDDER, "x", 1);
    CHECK(!isoline_error_source_position(error, &line, &column));
    CHECK(line == 7);
    CHECK(column == 7);
    CHECK(!isoline_error_source_position(NULL, &line, &column));
    isoline_error_delete(error);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    isoline_component_interface_t* interface_ = NULL;
    isoline_component_resource_type_t* type = NULL;
    CHECK(c_test_code_of(isoline_component_interface_new(NULL, 1, "a", 1, &interface_))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_interface_new("package a:b;", 12, "a:b/c", 5, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_resource_type_new("r", 1, NULL, NULL, NULL, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    REQUIRE(isoline_component_resource_type_new("r", 1, NULL, NULL, NULL, &type) == NULL);
    CHECK(c_test_code_of(isoline_component_interface_bind_resource(NULL, "r", 1, type))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(c_test_code_of(isoline_component_linker_define_interface(NULL, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(isoline_component_resource_type_copy(NULL) == NULL);
    isoline_component_resource_type_delete(type);
    isoline_component_interface_delete(NULL);
    isoline_component_resource_type_delete(NULL);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
