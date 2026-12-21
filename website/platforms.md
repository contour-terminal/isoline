# Platforms

This page says where Isoline runs, which engine runs a guest where, and how to build and install it on your
own computer. It does not list what each operating system does underneath (memory protection, fault handling,
unwinding): the [platform layer](https://github.com/contour-terminal/isoline/blob/master/docs/platform.md) records
that per system and architecture, and [cross-compiling](reference/cross-compiling.md) builds for another one.

## Where Isoline runs

--8<-- "README.md:platforms"

FreeBSD's support is on hold: its code is kept, but neither built nor tested in CI unless a change asks for it.

<!-- tiers:begin -->
The supported tiers of the first release, and what each promises, are published with 1.0 (P15b).
<!-- tiers:end -->

## Which engine runs where

The interpreter and the reference interpreter run on every platform Isoline builds for. The compiled engine needs a
code generator for the processor, which Isoline has for x86-64 and arm64; elsewhere a compiled engine refuses every
load (`EngineUnavailable`, naming the missing backend), and the interpreter runs the guest instead.
[Engines](embedding/engines.md) shows how a program picks one and asks, before it loads anything, whether the
compiled engine can run here.

The compiled engine's code is never writable and executable at once. On macOS it needs the hardened runtime's
`com.apple.security.cs.allow-jit` entitlement and nothing else; on Windows it registers its code's unwind
information and Control Flow Guard targets, and needs Arbitrary Code Guard off in a process that compiles.
[The security model](security-model.md#platform-hardening) says what each of these protects.

## Build it

[Build and run](get-started.md#what-you-need) says what you need, builds Isoline from source and runs the tool; on
Windows, [the build guide](https://github.com/contour-terminal/isoline/blob/master/docs/building.md) does.

## Install it

Isoline installs as a CMake package that a project outside its tree finds with `find_package(isoline)`. Its one
dependency, [core-cpp](https://github.com/contour-terminal/core-cpp), is not installed with it: install it first,
into the same prefix, built by the same compiler and standard library as your program, since the three link into one
program. From Isoline's source tree:

```sh
--8<-- "examples/website/commands/install.sh:install"
```

`-DISOLINE_MODULES=ON` also installs module `isoline`, for `import isoline;`; leave it out to install the headers
alone. A project then names the prefix (`-DCMAKE_PREFIX_PATH=<prefix>`), as [Use Isoline from
CMake](getting-started/cmake.md#find-an-installed-isoline) shows, and [C++ modules](reference/modules.md) says
which toolchains import the module.
