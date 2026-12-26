# core-cpp as an external dependency

Status: approved by the owner on 2026-12-24. Steps 1 and 2 of the
[order](#order) are built: core-cpp 0.28.0 has the package's `MANIFEST`, and Isoline chooses, finds and fetches
core-cpp. `vendor/core-cpp` is still in the tree, unused by the build, until step 3.

## Intent

A project that embeds Isoline must not have to compile it. That needs Isoline as an installable package, and an
installed Isoline needs core-cpp from outside: both a consumer and Isoline's own package build must be able to use
*one* installed core-cpp. Today Isoline always compiles the copy in `vendor/core-cpp`, unless a parent project
brings its own.

This is the first of four pieces of work. Each of the others gets a design of its own:

1. **core-cpp as an external dependency** (this document)
2. Installable components: `component`, `component_text`, `component_async_task`, then WASI and WIT
3. Package repositories: a GitHub repository with recipes and ready-built packages for Arch, a COPR for Fedora
4. Prebuilt archives for Windows x64 and macOS arm64, through the release pipeline (#455)

## Goals

- Isoline uses an installed core-cpp when a suitable one exists, and otherwise fetches one pinned release.
- `vendor/core-cpp` leaves the tree. Updating core-cpp becomes a change of one pin.
- The configure output says which core-cpp is used, and why an installed one was passed over.
- A distribution can require the installed core-cpp, so that its build never downloads core-cpp.
- Every developer preset and CI lane builds the same pinned core-cpp, whatever the machine has installed.

## Non-goals

- Any change to Contour. A core-cpp defined by the parent project keeps working exactly as today.
- Packaging core-cpp, libunicode or Isoline (piece 3), and prebuilt archives (piece 4).
- Making `vendor/wasm-c-api` external. It stays, with its check.
- Changing how Catch2 is found.

## Anti-goals

- A build that quietly links a core-cpp of the wrong version, or one lacking a module Isoline uses.
- A sanitizer or fuzzing build that quietly runs an uninstrumented core-cpp.
- A compiled-code cache that stays valid across a change of core-cpp.

## Approaches

| | An installed core-cpp | None installed | Trade-off |
|---|---|---|---|
| **1. Find, else fetch** | used | the pinned release is downloaded and built | one source of truth; a first offline build needs core-cpp installed |
| 2. Find, else vendored | used | the copy in the tree is built | always has the source, but keeps the re-vendoring |
| 3. Installed only | used | an error | simplest, but every contributor and CI job installs core-cpp first |

**The owner picked 1 (2026-12-24).** The offline advantage of 2 is already gone: a default build fetches libunicode
0.10.0 when it is not installed.

## Design

### Choosing core-cpp

`cmake/IsolineDependencies.cmake` decides in this order:

1. **The parent's.** `core::base` is already a target: used as today.
2. **`ISOLINE_CORE_CPP`**, a cache string:

| Value | Meaning | For |
|---|---|---|
| `auto` (default) | installed if suitable, else fetched | users |
| `system` | installed, else a configure error; never downloads core-cpp | distributions |
| `fetch` | always the pinned release | presets, CI, instrumented builds |

- `isoline-common` in `CMakePresets.json` sets `fetch`, so every preset inherits it. CI jobs that configure without a
  preset pass it themselves.
- With `ISOLINE_SANITIZE` or `ISOLINE_FUZZING`, `auto` means `fetch`, and `system` is a configure error: core-cpp has
  to be compiled with the same instrumentation, as `IsolinePedantic.cmake` does now. Coverage does not instrument
  core-cpp, so it needs no rule; its preset fetches like the others.
- `system` also stops Isoline from turning on core-cpp's fetching of libunicode.

### When an installed core-cpp is suitable

`find_package(core-cpp <pin>)`, with the pinned `major.minor.patch`. core-cpp's version file accepts the same minor
version and an equal or newer patch. The package must also have:

- every `core::` target this configuration links, `core::net_tls` only with `ISOLINE_WITH_TLS`. The list is one table
  in CMake; a lint test holds it to the `core::` names the build files use.
- its `MANIFEST` and `core/Config.hpp`, for the build identity (below).
- static libraries only. A shared core-cpp could be upgraded underneath an existing Isoline, whose compiled-code cache
  would not notice.
- on ELF, position-independent code, when `ISOLINE_C_API` is on (see [The C API](#the-c-api)).

An unsuitable package is an error naming the reason with `system`. With `auto` it is one status line, and the fetch
follows. No target of a rejected package may stay defined, or the fetched copy's targets collide with it, so the
check has to happen before its targets reach Isoline's directory scope.

```
[isoline] core-cpp: installed 0.27.1 (/usr/lib64/cmake/core-cpp)
[isoline] core-cpp: fetched v0.27.0 (installed 0.26.0 passed over: needs 0.27.0 or a newer 0.27)
[isoline] core-cpp: fetched v0.27.0 (installed 0.27.0 passed over: it has no core::text)
```

Compiler and standard library compatibility stays the packager's job for now, as it is for Isoline's documentation
today. Within a distribution, one toolchain builds both.

### Fetching

- **What:** the `core-cpp-v<version>-vendor.tar.gz` asset of core-cpp's GitHub release. Checked for v0.27.0: the
  files both hold are byte-identical to `vendor/core-cpp`; it adds the `tui` module, which Isoline keeps switched
  off, and its `MANIFEST` header differs.
- **The pin:** version and SHA-256 in one small file, `cmake/IsolineCoreCppPin.cmake`. The URL is derived from the
  version.
- **How:** Isoline's own `isoline_download_with_retry()`, which verifies the hash, and then an extraction. Not CPM:
  CPM's bootstrap is itself a file of core-cpp. The archive's own check (`MODE=check`) runs once after extraction.
- **Where:** beneath the build tree. If `CPM_SOURCE_CACHE` is set, the archive is kept there and shared by all
  trees; a consumer's configure writes nowhere else. A tree that has its copy configures again without the network.
- **Then** `add_subdirectory()` with today's options, `SYSTEM EXCLUDE_FROM_ALL`.

Two consequences, both accepted with the choice of approach 1:

- Isoline's source archive no longer contains core-cpp.
- A failed download stops the configure, with a message naming the three ways out: install core-cpp, set
  `CPM_SOURCE_CACHE`, or point `ISOLINE_CORE_CPP_SOURCE_DIR` at a copy.

### Working on both projects at once

`ISOLINE_CORE_CPP_SOURCE_DIR` names a core-cpp source tree to build instead of the pinned release. It replaces the
trial re-vendoring of an unreleased core-cpp. It overrides `ISOLINE_CORE_CPP`, prints a status line saying so, and is
never set by a preset. A plain checkout has no `MANIFEST`; for such a tree Isoline hashes its files itself.

A pull request that needs an unreleased core-cpp is developed against `ISOLINE_CORE_CPP_SOURCE_DIR` and stays a draft,
its CI red, until core-cpp releases. core-cpp's release check accepts only final `vX.Y.Z` tags, and this design does not
change that.

### Build identity

The compiled-code cache's identity hashes core-cpp's `MANIFEST` and its generated `core/Config.hpp`, so that a
changed core-cpp invalidates cached code. That stays. The fetched archive has a `MANIFEST`; an installed core-cpp does
not, so **core-cpp has to change first**:

- its install puts a `MANIFEST` (a digest of every source file it was built from) into its package directory, for a
  build from a checkout and from the vendor archive alike;
- `core-cppConfig.cmake` sets `core-cpp_MANIFEST` to that file, and says whether the libraries are
  position-independent, which the C API needs to know.

This goes out as a core-cpp minor release, which Isoline then pins. An installed core-cpp and a fetched one may give
different identities. That costs a recompilation, never a wrong result.

### The C API

The C API is on by default, and today it assumes that core-cpp is compiled in the same build:

- **The shared library** links position-independent copies ("twins") of `isoline_core` and of every core-cpp library
  beneath it, each recompiled from its sources. An installed core-cpp has no sources to recompile. So its libraries
  are linked as they are, which on ELF needs them built with `CMAKE_POSITION_INDEPENDENT_CODE=ON`. Only
  `isoline_core` still gets a twin, so Isoline's own code stays position-dependent for C++ embedders. Whether
  a position-independent core-cpp costs C++ embedders anything is not known yet: the call round-trip benchmark
  measures it before this lands, and a cost it can show comes back to the owner.
- **The static library** installs its own copies of core-cpp's archives beneath `<libdir>/isoline/`. With an installed
  core-cpp it copies nothing: `isoline-c.pc` names the installed archives in `Libs.private`, and static linking needs
  core-cpp's development package. `tests/c/CheckInstall.cmake` checks both forms.

A fetched core-cpp keeps today's behaviour in both.

### Isoline's own package

For C++ consumers nothing changes: `isolineConfig.cmake` calls `find_dependency(core-cpp <major.minor>)`, and Isoline does
not install core-cpp. One gap appears: with `fetch`, a packager without an installed core-cpp needs its source to
install it. The documentation then points at core-cpp's release archive, and no longer at `vendor/core-cpp`.

## What changes in the tree

| Area | Change |
|---|---|
| `vendor/core-cpp/` | removed |
| `cmake/IsolineDependencies.cmake` | the choice, the check and the fetch; best split into a file of its own |
| `cmake/IsolineDownload.cmake` | the CPM bootstrap is read from the chosen core-cpp, not from `vendor/`; Catch2's fetch needs it even when core-cpp is installed, and then core-cpp's package or Isoline must supply it |
| `cmake/IsolinePedantic.cmake` | `ISOLINE_VENDORED_CORE_CPP` becomes "core-cpp is built from source here" |
| `cmake/IsolineInstall.cmake`, `tests/cmake/check-install.cmake` | build the install tests' core-cpp from the resolved source directory; an installed core-cpp is used as it is |
| `src/isoline/CMakeLists.txt`, `src/isoline/cache/CMakeLists.txt` | the include paths and `ReplacedGlobalAllocation.cpp` come from the resolved directory; two cache tests exist only with core-cpp's source, as now |
| `src/isoline/c/CMakeLists.txt`, `cmake/IsolinePicTwins.cmake`, `tests/c/CheckInstall.cmake` | an installed core-cpp gets no twins and is not copied into the static C library's directory |
| CI | `vendor-check` keeps only `wasm-c-api`; the archive is cached between runs |
| `scripts/` | path rules naming `vendor/core-cpp` (`ci-plan`, `windows-affected`, `tidy-selection`, `check-site-pages`) follow the pin file instead: a new pin selects what a re-vendoring selects today |
| `NOTICE`, `AGENT.md`, `docs/`, the website's install commands | describe the new arrangement |

The 1.0 plan's Task 27 names `ISOLINE_CORE_CPP=vendored|system`; this replaces it.

## Testing

- **The choice, in CMake script tests** against small fake packages: suitable, wrong minor, older patch, missing
  target, missing `MANIFEST`, shared libraries, position-dependent libraries with the C API on and off, none; each with `auto` and `system`; the sanitizer rule; the parent's core-cpp.
- **The fetch**, against local files: a good archive, a wrong hash, a cached archive used without a download.
- **End to end:** one CI job installs the pinned core-cpp and configures Isoline with `system` and downloads blocked.
  It builds with the C API on, runs the cache's unit tests (which cover the identity) and the C API's, and installs
  and consumes Isoline from C++ and from C, shared and static.
- **No regression:** all existing lanes, which now fetch.

## Order

1. core-cpp: install the `MANIFEST`, state position independence in the package, release.
2. Isoline: re-vendor that release, add the choice with the fetch, and prove it while `vendor/` still exists.
3. Isoline: remove `vendor/core-cpp` and move everything that names it.

Steps 2 and 3 may be one pull request, in separate commits.

## Calls made in this document, not by the owner

- Every preset and CI lane sets `fetch`.
- An installed core-cpp must be static and, for the C API on ELF, position-independent. The packages of piece 3 are
  built so.
- The static C library refers to an installed core-cpp instead of copying it.
- No support for core-cpp pre-releases.
- The fetch takes core-cpp's release archive, without CPM.

## Left to the builder

File and function names, how a package is probed without leaking its targets, how CI caches the archive, and the
exact messages.
