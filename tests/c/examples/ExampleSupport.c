/* SPDX-License-Identifier: Apache-2.0 */
/* The engine an upstream example runs on (IsolineExamplePrelude.h): the row's, made through the public C API.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define ISOLINE_EXAMPLE_SUPPORT
#include "IsolineExamplePrelude.h"

wasm_engine_t* isoline_example_engine_new(isoline_execution_engine_t engine,
                                          uint64_t const* limits,
                                          size_t count)
{
    isoline_engine_options_t* options = NULL;
    wasm_engine_t* made = NULL;
    isoline_error_t* error = isoline_engine_availability(engine);
    if (error != NULL)
    {
        /* RunExample.cmake reads the status as a skip: this host cannot run the row's engine. */
        fprintf(stderr, "isoline_example_engine_new: %s\n", isoline_error_message(error));
        isoline_error_delete(error);
        exit(ISOLINE_EXAMPLE_SKIPPED);
    }
    error = isoline_engine_options_new(&options);
    if (error == NULL)
        error = isoline_engine_options_set_engine(options, engine);
    for (size_t index = 0; error == NULL && index + 1 < count; index += 2)
        if (limits[index] != 0)
            error =
                isoline_engine_options_set_limit(options, (isoline_limit_t) limits[index], limits[index + 1]);
    if (error == NULL)
        error = isoline_engine_new(options, &made);
    if (error != NULL)
        fprintf(stderr, "isoline_example_engine_new: %s\n", isoline_error_message(error));
    isoline_error_delete(error);
    isoline_engine_options_delete(options);
    return made;
}
