# SPDX-License-Identifier: Apache-2.0
#
# The upstream wasm-c-api examples run as tests (plan P17a, D11): one row each,
#
#   name|engines|limits|comparison|labels|reason
#
#   engines        the engines it runs on, comma-separated (reference, interpreter, compiled);
#   limits         its stores' limits, given to the example prelude: <limit>=<value>, <limit> an ISOLINE_LIMIT_
#                  constant's name after the prefix in lower case, several joined by '+'; - for the defaults;
#   comparison     how its output is held to golden/<name>.txt (RunExample.cmake: exact, masked, sorted-lines);
#   labels         CTest labels beyond c-api, comma-separated; none: -;
#   reason         why the row is as it is, where it is not plain (no semicolon: a row is a list element).
#
# Each row and engine is the program and the test c_api.example.<name>.<engine>. Adding an example is a row,
# a golden written by hand from its source, and its files in vendor/wasm-c-api (cmake/WasmCApiVendor.cmake).
# A row whose <name>.c lies beside this file runs that source instead, in the upstream example directory: a
# wrapper that includes an upstream example to correct a call of it, and names the correction.
set(ISOLINE_C_EXAMPLE_ROWS
    "callback|reference,interpreter,compiled|-|exact|-|"
    "finalize|reference,interpreter,compiled|instances=250000|exact|memory|it makes 200002 instances in one store, past the default 10000, so its row raises the store's limit, and its finalizers run at wasm_store_delete(), where Isoline ends a store"
    "global|reference,interpreter,compiled|-|exact|-|"
    "hello|reference,interpreter,compiled|-|exact|-|"
    "hostref|reference,interpreter,compiled|-|masked|-|it prints the host references' addresses"
    "memory|reference,interpreter,compiled|-|exact|-|"
    "multi|reference,interpreter,compiled|-|exact|-|"
    "reflect|reference,interpreter,compiled|-|exact|-|"
    "serialize|compiled|-|exact|-|only the compiled engine has code to serialize"
    "start|reference,interpreter,compiled|-|exact|-|"
    "table|reference,interpreter,compiled|-|exact|-|"
    "threads|reference,interpreter,compiled|-|sorted-lines|threading|POSIX only (pthread.h, usleep), gnu11: its threads print in an order no run repeats. Its stores are made on threads of the default 512 KiB stack, which wasm_store_new() fits them to (ISOLINE_STACK_FIT_THREAD): the default limits, fewer nestings"
    "trap|reference,interpreter,compiled|-|exact|-|trap.c calls its i32 exports with an empty results vector (an upstream bug): the golden records Isoline's result-count trap, until the pin moves past the fix"
    "trap_called|reference,interpreter,compiled|-|exact|-|trap.c with room for each export's result (trap_called.c, beside this file): the callback's own trap and unreachable's, which trap's row never reaches")
