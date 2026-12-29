# The context-slots guest

wasi-sdk 34 keeps the C stack pointer of `wasm32-wasip3` in the component model's context slot 0, so a function with a
stack frame calls `context.get` once and `context.set` about twice. These guests measure what that costs (issue #576):

| loop | an iteration | context slots |
|---|---|---|
| `get` | reads the stack pointer | 1 get |
| `getset` | reads it and writes it back changed | 1 get, 1 set |
| `sqrt` | `std::sqrt` | none: the control |
| `sin` | `std::sin`, whose callees keep a frame | several |
| `malloc` | `std::malloc` and `std::free` | several |

`component.wasm <loop> <n>` runs a loop and prints its result as `checksum <number>`. `core.wasm` exports the last three
as `loop_<name>`; its stack pointer is a global, so it has no `get` and no `getset`.

Both are committed, so that no build needs the SDK. From this directory, with wasi-sdk 34's `clang++` (23.1.0):

```sh
clang++ --target=wasm32-wasip3 -O3 context-slots.cpp -o component.wasm
clang++ --target=wasm32-wasip1 -O3 -DNO_MAIN -mexec-model=reactor -Wl,--export=loop_sqrt,--export=loop_sin,--export=loop_malloc context-slots.cpp -o core.wasm
```

`python3 -I benchmarks/component/measure.py run --benchmark context-slots` measures them; `docs/performance.md` has the
results.

`getset` flips a bit of the stack pointer in each iteration, and restores the original after the loop, because Wasmtime
50.0.3 removes a write of the value just read: the loop would be empty, and its time no access's. As they are, both bare
loops keep every access, in wasi-sdk's code and in Wasmtime's.
