# Debugging a guest

[`main.cpp`](main.cpp) is a small C++ program to debug with `isoline debug`, which speaks the Debug Adapter
Protocol on its standard input and output. An editor starts it; you do not.

## Build

With [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) in `$WASI_SDK_PATH`, the version `scripts/tools.lock` pins
or a later one:

```sh
"$WASI_SDK_PATH/bin/clang++" --target=wasm32-wasip3 -g -O0 -fno-exceptions --no-wasm-opt main.cpp -o program.wasm
```

`-g` writes the debug information. `--no-wasm-opt` is a flag of the compiler driver, not `-Wl,`: `wasm-opt`, which
the driver runs where it finds it, would move the code away from what the debug information says.
`-fno-exceptions`: without it, this SDK's `wasm32-wasip3` program does not link (`__cxa_throw`).

## The editors

Each file names `isoline` as a program on your `PATH`, and `program.wasm` in this directory.

| Editor | File | Where it goes |
|---|---|---|
| Neovim, nvim-dap | [`nvim.lua`](nvim.lua) | Your configuration, or `:luafile nvim.lua`. |
| Helix | [`languages.toml`](languages.toml) | `.helix/languages.toml`; then `:debug-start program program.wasm`. |
| Emacs, dape | [`dape.el`](dape.el) | Your configuration, or `M-x load-file`. |
| VS Code | [`launch.json`](launch.json) | `.vscode/launch.json`, with the extension of [`editors/vscode`](../../editors/vscode). |

## To know

- A code other than 0 that `main` returns arrives as 1; `exit()` arrives with its own code. A trap stops the program
  where it happened.
- A guest that waits can be paused, and shows no stack yet.
- Expressions in the watch list and the console are not C: they read values, and call nothing.
