# Determinism

The WebAssembly specification leaves a few results open: which NaN an arithmetic operation on a NaN returns,
and what some relaxed SIMD instructions compute. Production mode takes whatever the host computes fastest.
This page shows Deterministic mode, which makes every engine on every host return the same. It does not
cover the native stack grant the compiled engine needs in that mode; the
[contract's deterministic mode section](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#deterministic-mode) does.

## Canonical NaNs

Ask for it in the engine's configuration:

```cpp
--8<-- "examples/website/deterministic_nan.cpp:config"
```

This guest adds 1 to a NaN with a payload of its own:

```cpp
--8<-- "examples/website/deterministic_nan.cpp:guest"
```

In Deterministic mode the result is the canonical NaN, the same bits everywhere:

```text
--8<-- "examples/website/deterministic_nan.expected.txt"
```

The step limit is counted alike everywhere too, so a guest stopped by `maxSteps` stops at the same point on
every engine and host.
