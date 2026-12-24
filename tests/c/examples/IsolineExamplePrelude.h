/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Force-included (-include) into each upstream wasm-c-api example (plan P17a, D11, I7), which runs verbatim:
 * it redirects the example's wasm_engine_new() to isoline_example_engine_new() of the test-support library,
 * which makes an engine of the row's engine and limits through the public isoline_engine_new(). The row gives
 * them as compile definitions: ISOLINE_EXAMPLE_ENGINE (an ISOLINE_EXECUTION_ENGINE_ constant) and
 * ISOLINE_EXAMPLE_LIMITS (",<limit>,<value>" pairs, empty for the defaults). The support library itself
 * defines ISOLINE_EXAMPLE_SUPPORT, and takes the declaration alone.
 *
 * wasm.h is included first, through isoline.h, which gives its functions the library's annotation, so that
 * the macro below never meets wasm.h's own declaration of wasm_engine_new(): the example's #include "wasm.h"
 * finds its guard set. Nothing of this reaches isoline_c.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <isoline/c/isoline.h>

#if !defined(ISOLINE_EXAMPLE_SUPPORT) \
    && (!defined(ISOLINE_EXAMPLE_ENGINE) || !defined(ISOLINE_EXAMPLE_LIMITS))
    #error "an example row defines ISOLINE_EXAMPLE_ENGINE and ISOLINE_EXAMPLE_LIMITS"
#endif

/** The exit status of an example whose engine this host cannot run: RunExample.cmake reports it as skipped.
 */
#define ISOLINE_EXAMPLE_SKIPPED 77

#if defined(__cplusplus)
extern "C"
{
#endif

    /**
     * An engine of @p engine whose stores keep to @p limits, @p count values of pairs of an ISOLINE_LIMIT_
     * key and its value (a pair of key 0 is none); NULL, having said why on standard error, when it cannot be
     * made. Where this host cannot run @p engine at all, the program exits with ISOLINE_EXAMPLE_SKIPPED.
     */
    wasm_engine_t* isoline_example_engine_new(isoline_execution_engine_t engine,
                                              uint64_t const* limits,
                                              size_t count);

#if defined(__cplusplus)
}
#endif

#if !defined(ISOLINE_EXAMPLE_SUPPORT)
    /* A leading pair of key 0, so that a row without limits gives an array all the same. */
    #define ISOLINE_EXAMPLE_LIMIT_PAIRS ((uint64_t const[]) { 0, 0 ISOLINE_EXAMPLE_LIMITS })
    #define wasm_engine_new()                                   \
        isoline_example_engine_new(ISOLINE_EXAMPLE_ENGINE,      \
                                   ISOLINE_EXAMPLE_LIMIT_PAIRS, \
                                   sizeof ISOLINE_EXAMPLE_LIMIT_PAIRS / sizeof(uint64_t))
#endif
