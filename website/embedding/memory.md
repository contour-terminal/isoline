# Memory

Every byte of a guest's linear memory comes from an allocator you give the store, an `IMemoryAllocator`.
This page shows one that counts what it hands out, and one that declines to grow. It does not cover shared
memories, or memories laid out for guard pages; the contract's sections on
[memory provision](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#memory-provision) and [bounds checks](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#bounds-checks-explicit-or-guard-pages) do.

## Count what guests use

`HeapMemoryAllocator` keeps each memory on the heap. An allocator of your own can wrap it: here, every
memory it allocates, and every grow, is added to a count:

```cpp
--8<-- "examples/website/custom_allocator.cpp:allocator"
```

Give it to the store in place of the heap allocator. It must outlive the store:

```cpp
--8<-- "examples/website/custom_allocator.cpp:use"
```

```text
--8<-- "examples/website/custom_allocator.expected.txt"
```

## Decline to grow

An allocator decides every grow, after the store's own limits. A memory that refuses one with
`Refusal::Embedder` leaves the guest a -1 from `memory.grow`, as a store limit does:

```cpp
--8<-- "examples/website/declined_grow.cpp:memory"
```

```cpp
--8<-- "examples/website/declined_grow.cpp:grow"
```

An allocator must also give each memory the inaccessible guard past its end that the engine's code relies
on. `Engine::requiredGuardBytes()` says how many bytes: none where every access is bounds-checked, as the
interpreter's are, and more for a compiled engine that leaves bounds checks to guard pages. A memory with
too little is refused with `Refusal::Guard`.

```cpp
--8<-- "examples/website/declined_grow.cpp:guard"
```

```text
--8<-- "examples/website/declined_grow.expected.txt"
```
