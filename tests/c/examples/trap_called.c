/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The upstream trap example (vendor/wasm-c-api/example/trap.c), run verbatim but for one thing: each export
 * it calls is given room for the one i32 it returns, where trap.c passes an empty results vector (its lines
 * 110-111, an upstream bug that later upstream versions fix). Isoline refuses trap.c's calls before the guest
 * runs, so its own row never reaches the callback's trap nor unreachable; this row reaches both.
 *
 * Every wasm_func_call() of trap.c goes through c_example_sized_call() below, which calls the real one with
 * a results vector of the function's own arity when the example's is empty.
 */
#include <isoline/c/isoline.h>

/* The most results an export of trap.wat returns. */
#define C_EXAMPLE_MAX_RESULTS 1

static wasm_trap_t* c_example_sized_call(wasm_func_t const* func,
                                         wasm_val_vec_t const* args,
                                         wasm_val_vec_t* results)
{
    wasm_val_t values[C_EXAMPLE_MAX_RESULTS];
    wasm_val_vec_t sized;
    size_t const arity = wasm_func_result_arity(func);
    if (results->size != 0 || arity == 0 || arity > C_EXAMPLE_MAX_RESULTS)
        return wasm_func_call(func, args, results);
    sized.size = arity;
    sized.data = values;
    return wasm_func_call(func, args, &sized);
}

#define wasm_func_call c_example_sized_call
#include "trap.c"
