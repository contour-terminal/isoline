# Use Isoline from CMake

This page shows the two ways a CMake project gets Isoline: built along with it from source, or found as an
installed package. It does not cover installing Isoline itself, or `import isoline;`, which the
[C++ modules guide](https://github.com/contour-terminal/isoline/blob/master/docs/modules.md) covers, with the
toolchains that support it.

## Build it along with your project

`FetchContent` downloads Isoline and builds it as part of your project, which then links its targets as its own:

```cmake
--8<-- "examples/website/project/CMakeLists.txt:project"
```

`isoline::core` is the engine. `isoline::text` adds reading WebAssembly text (`.wat`), which the examples on this
site use; a program that loads only binaries links `isoline::core` alone.

## Find an installed Isoline

Against an installed Isoline, `find_package` names the components your program uses, and their targets are
the same:

```cmake
--8<-- "examples/CMakeLists.txt:installed"
```

This is how the examples of this site build outside Isoline's tree, and a CI test does exactly that against an
installed package. Tell CMake where the package lies with `CMAKE_PREFIX_PATH`:

```sh
--8<-- "examples/website/commands/installed.sh:configure"
```

## Where to go next

- [Your first embedding](first-embed.md): the program that goes with the project above.
- [Embedding (C++)](../embedding/index.md): engines, host functions, errors and limits.
