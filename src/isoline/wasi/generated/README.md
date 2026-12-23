# Generated WASI 0.3.2 host bindings

Everything in this directory but this file and `.clang-format` is written by `isoline-wit-generator` from the
union world `isoline:host/wasi` (`wit/isoline/host.wit`) over the vendored WASI 0.3.2 WIT (`wit/wasi/0.3.2/`),
into the namespace `isoline::wasi::generated`. Do not edit it by hand: change the generator or the WIT, then

```sh
cmake --build --preset clang-asan --target wasi-bindings-regenerate
```

The CTest `wasi-bindings-up-to-date` (label `lint`) regenerates into the build tree and fails on any difference;
`tests/wasi/WasiBindings_test.cmake` holds the generator's arguments. `.clang-format` keeps the formatter out: the
generator's text is the reference, byte for byte (LF line ends, `.gitattributes`).

`isoline_wasi` compiles every package but `wasi:http`, which P14b's `isoline_wasi_http` will compile; until then
`isoline_wasi_bindings_check` builds it, and every header alone (`WasiBindings.compileClean`).
