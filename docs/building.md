# Building and installing

How to build Isoline, run its tests, install it, and use it from another CMake project. For a first try, the
[README](../README.md#try-it) has a shorter way; for working on Isoline itself, see
[CONTRIBUTING.md](../CONTRIBUTING.md#building-and-testing).

## Building

Requirements: CMake 3.25 or newer, Ninja, a C++23 compiler (GCC, Clang, Apple Clang or MSVC) and
Catch2 v3 for the tests (or `-DISOLINE_FETCH_DEPS=ON` to fetch it).

```sh
cmake --preset clang-asan          # Clang, Debug, ASan + UBSan, clang-tidy
cmake --build --preset clang-asan
ctest --preset clang-asan
```

Other presets: `clang-release`, `clang-coverage`, `gcc-debug`, `gcc-release`, `macos-clang` and `msvc-debug`
(from a Visual Studio Developer Command Prompt); `clang-fuzz` and `clang-fuzz-asan` build the fuzz targets
with libFuzzer. Every preset builds into `out/<preset>/`.

On Linux, Ninja links only one or two executables at once, more where half the memory holds more, at 8200 MiB each
(`cmake/IsolineLinkPool.cmake`): linking a debug test executable takes up to 8.4 GB. The memory is the machine's, or
the cgroup's limit where that is smaller. Your own `CMAKE_JOB_POOLS` or `CMAKE_JOB_POOL_LINK` replaces that. The two
compiles that take over 4 GB are limited the same way (`cmake/IsolineCompilePool.cmake`), to what half the memory
holds. Before CMake 4.2, a build with more than about 18.4 GiB of memory does not limit them. `CMAKE_JOB_POOLS` or
`CMAKE_JOB_POOL_COMPILE` replaces that.

## Where core-cpp comes from

Isoline is built on [core-cpp](https://github.com/contour-terminal/core-cpp). A parent project that defines core-cpp's
targets provides it ([below](#as-a-subproject)). Otherwise `ISOLINE_CORE_CPP` says where it comes from:

| `ISOLINE_CORE_CPP` | core-cpp is | For |
|---|---|---|
| `auto` (default) | an installed one if it is suitable, else the pinned release | users |
| `system` | an installed one, or the configure fails; nothing is downloaded | distributions |
| `fetch` | always the pinned release; the presets set this | development, CI |

The configure says which one it took, and why it passed over an installed one:

```text
-- [isoline] core-cpp: installed 0.28.1 (/usr/lib64/cmake/core-cpp)
-- [isoline] core-cpp: fetched v0.28.0 (installed 0.27.0 passed over: needs 0.28.0 or a newer 0.28)
```

**The pinned release** is the one `cmake/IsolineCoreCppPin.cmake` names. Its archive is downloaded once per build tree
and checked against the digest there. With `CPM_SOURCE_CACHE` set, the archive is kept in that directory for every
tree.

**An installed core-cpp** is suitable if it is the pinned version or a later patch release of it, and has:

- every module Isoline links: `core::text`, so libunicode has to be installed too, and `core::net_tls` with
  `ISOLINE_WITH_TLS`; with `ISOLINE_TESTING` also `core::testing`;
- static libraries;
- on Linux and FreeBSD, position-independent code, unless `ISOLINE_C_API` is off. Configure core-cpp and
  libunicode with `-DCMAKE_POSITION_INDEPENDENT_CODE=ON`.

For the C API's shared library to keep its control-flow protection (Intel CET, arm64's BTI), core-cpp and libunicode have
to be compiled with it too, `-fcf-protection=full` or `-mbranch-protection=standard`: one unmarked object
unmarks the library.

It has to be built by a compiler and a standard library compatible with Isoline's; the configure does not check that.
A build with `ISOLINE_SANITIZE` or `ISOLINE_FUZZING` always compiles core-cpp itself, since core-cpp has to be
instrumented as well: `auto` then fetches, and `system` is an error.

**To work on both projects at once**, point `ISOLINE_CORE_CPP_SOURCE_DIR` at a core-cpp checkout. It is built instead of
the pinned release, whatever `ISOLINE_CORE_CPP` says, and an edit in it is a new build identity.

`-DISOLINE_CORE_CPP=system` never downloads core-cpp or libunicode. For a build that may download nothing at all, leave
`ISOLINE_FETCH_DEPS` off, as it is by default, and have Catch2 installed or `ISOLINE_TESTING` off.

## Installing

A top-level build installs as the CMake package `isoline` (`-DISOLINE_INSTALL=OFF` turns that off), with
the components `core` (`isoline::core`), `text` (`isoline::text`, the text format), `cache` (`isoline::cache`,
the engine-free ahead-of-time cache), `dwarf` (`isoline::dwarf`, a reader of debug information) and
`json` (`isoline::json`, JSON values), both on the standard library alone, `symbols` (`isoline::symbols`, the
source behind a module's code, for a debugger; on `core`, `dwarf` and `json`) and `dap`
(`isoline::dap`, the debug server). The component model
(`isoline::component`, `isoline::component_text`) is not installed yet: an embedder of components builds
Isoline as a subproject (`add_subdirectory`) for now. Its one dependency,
[core-cpp](https://github.com/contour-terminal/core-cpp), is not installed with it: install core-cpp
first, into the same prefix, built by the same compiler and standard library as the consumer. The first command below
downloads the release Isoline pins and checks its digest:

```sh
cmake -DARCHIVE_DIR=out -P cmake/IsolineCoreCppArchive.cmake
tar -xzf out/core-cpp-v0.28.0-vendor.tar.gz -C out
cmake -S out/core-cpp-v0.28.0 -B out/core-cpp -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCORE_CPP_INSTALL=ON -DCORE_CPP_TESTING=OFF -DCORE_CPP_CATCH2_MAIN=OFF \
      -DCORE_CPP_BUILD_EXAMPLES=OFF -DCORE_CPP_FETCH_DEPS=OFF \
      -DCORE_CPP_WITH_TUI=OFF -DCORE_CPP_WITH_TUI_OUTPUT=OFF -DCORE_CPP_WITH_TUI_CORE=OFF \
      -DCORE_CPP_WITH_TLS=OFF -DCORE_CPP_WITH_TEXT=OFF -DCORE_CPP_WITH_SYSTEMD=OFF
cmake --build out/core-cpp
cmake --install out/core-cpp --prefix <prefix> --component core-cpp
cmake --install out/clang-release --prefix <prefix> --component isoline
```

A consumer configured with `-DCMAKE_PREFIX_PATH=<prefix>` then finds it:

```cmake
find_package(isoline 1.0 REQUIRED COMPONENTS core)
target_link_libraries(app PRIVATE isoline::core)
```

## As a subproject

A parent project that adds Isoline as a subdirectory may bring its own core-cpp (Contour does); Isoline then
uses the `core::base` it finds. The cache's build identity hashes that core-cpp's `MANIFEST` and its generated
`core/Config.hpp`, so a copy without them is a configure error; `-DISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP=ON`
leaves core-cpp out of the identity instead, and cached objects then survive a change of it.

## Cross-compiling

From a Linux host, Isoline also cross-compiles for Windows (clang-cl, tests under wine) and arm64
(clang, tests under qemu); see [docs/cross-compiling.md](cross-compiling.md).

## The module model alone

With `-DISOLINE_BINARY_ONLY=ON` the build has one library, `isoline::binary`: the module model
(`isoline/binary/Module.hpp`) with its decoder, its encoder and the name section. It links nothing but `core::base`, so
it builds where no engine does, such as with Emscripten. It is for a program that makes or reads modules and lets
something else run them, for example a compiler inside a web page. There are no engines, tools, C API or install rules
in such a build, and it cannot be combined with the full library in one: there the same sources are part of
`isoline::core`.

The preset `emscripten-binary` builds it as WebAssembly, with Emscripten 7.0.5 in CI, and runs its tests in node. It
finds the toolchain by the environment variable `EMSDK`, which `emsdk_env.sh` sets.

## As a C++ module

With `-DISOLINE_MODULES=ON` (CMake 4.3 or newer, a Ninja generator for the installed package), or one of
the module presets `clang-modules`, `clang-modules-release`, `gcc-modules`, `msvc-modules` and
`msvc-wine-modules`, the build also offers the C++ module `isoline`: a consumer writes `import isoline;`
instead of including the headers, and links `isoline::core_module` instead of `isoline::core`. The module
re-exports every public name of the headers, which stay the one source of truth, and installs as source,
built in the consumer with its own flags. [docs/modules.md](modules.md) has the supported
toolchains, `import std;`, and the recipe by which each later public library adds its own module.

## Compiler cache

Compiles go through a compiler cache when one is installed (Pace's `pace-cc`, else `ccache`). With a
local `pace-node`, `cmake --preset clang-asan -DPACE_SCHEDULER=127.0.0.1:6674` also dispatches misses
through its admission queue; see [docs/compile-cache.md](compile-cache.md).
