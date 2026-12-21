# Limits

A guest you did not write may loop forever or ask for all the memory there is. This page shows the limits a
store sets on its guests, and what a guest sees when it reaches one. It does not list every limit; the
[contract's limits section](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#limits) does, with each one's default and what exceeding it does. Stopping a
guest from outside, at any moment, is [Interrupts](interrupts.md).

A store's limits are fixed when it is made: `StoreOptions::limits`, in place of the engine's
(`EngineConfig::store`).

## A step budget

`maxSteps` counts the calls and loop rounds a store's guests run. Past it, the call traps:

```cpp
--8<-- "examples/website/limits.cpp:limits"
```

```cpp
--8<-- "examples/website/limits.cpp:ended"
```

```text
--8<-- "examples/website/limits.expected.txt"
```

## A memory cap

`maxMemoryBytes` caps the bytes of all the store's memories together. A guest's `memory.grow` past it
does not trap: it returns -1, as the specification lets a grow fail, and the guest decides what to do. This
guest starts with one page of 64 KiB:

```cpp
--8<-- "examples/website/memory_cap.cpp:guest"
```

Its store allows two pages:

```cpp
--8<-- "examples/website/memory_cap.cpp:cap"
```

To learn why a grow was refused, open an invocation scope around the calls; it records the first refusal:

```cpp
--8<-- "examples/website/memory_cap.cpp:grow"
```

```text
--8<-- "examples/website/memory_cap.expected.txt"
```

The first grow reached the cap and was granted; the second would have passed it. A failed call carries the
same record in its `CallError::refusedGrowth`, so a guest that gave up after a -1 can be told from one that
failed on its own. Your allocator can refuse a grow too: [Memory](memory.md) shows how.
