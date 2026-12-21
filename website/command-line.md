---
hide:
  - navigation
---

# Command line

The `isoline` tool runs WebAssembly programs and converts them between forms. The examples here use
`gcd.wat` from [Get started](get-started.md#run-your-first-program).

Three kinds of files come up:

| File | What it is |
|---|---|
| `.wat` | WebAssembly as text, for people to read and write |
| `.wasm` | the same program as a compact binary, which is what compilers produce |
| `.isoline` | the program already compiled to native code for your computer |

## Run a program

Name the file, then the function to call and its arguments:

```console
--8<-- "examples/website/cli/run.console"
```

It takes `.wat`, `.wasm` and `.isoline` files alike. Leave out `--invoke`, and Isoline calls the
program's `_start` function, if it has one.

Isoline remembers the native code it makes, so the second run of the same `.wasm` or `.wat` file starts
faster.

!!! note "What `run` can't do yet"

    Programs that need something from the outside, such as files or the clock, don't run from the command
    line yet. That support (WASI 0.3) is being built. In [your own application](embedding/host-functions.md)
    you can already give a guest any function you like.

## Convert between text and binary

`compile` turns text into a binary, and `disassemble` turns a binary back into text:

```console
--8<-- "examples/website/cli/convert.console"
```

`disassemble` is handy for a look inside a `.wasm` file that somebody else made.

## Compile ahead of time

`aot` does the compiling now, so that running needs none of it:

```console
--8<-- "examples/website/cli/aot.console"
```

The `.isoline` file is for your own computer and your own user account. To share a program, share the
`.wasm`.

## When something goes wrong

Take a guest that divides two numbers, `divide.wat`:

```wat
--8<-- "examples/website/cli/divide.wat"
```

Dividing by zero stops the guest. WebAssembly calls that a *trap*, and Isoline tells you which one:

```console
--8<-- "examples/website/cli/trap.console"
```

A guest that does not compile is refused before anything runs, with the file, line and column of the mistake:

```wat
--8<-- "examples/website/cli/typo.wat"
```

```console
--8<-- "examples/website/cli/compile-error.console"
```

In scripts, the exit status tells you what happened:

| Status | Meaning |
|---|---|
| 0 | it worked |
| 134 | the guest trapped, on every OS |
| 125 | Isoline couldn't do what you asked: a wrong option, say, or a file it can't read |
| 126 | the file was found, but it can't be run or converted |
| 127 | there is no such file |

A WASI component's own exit status passes through as it is, even one of 125 to 127, so for a component these
numbers are a hint, not proof: the [reference](https://github.com/contour-terminal/isoline/blob/master/docs/cli.md#exit-status) has the details.

## Find every option

`isoline help` lists them all. The
[command-line reference](https://github.com/contour-terminal/isoline/blob/master/docs/cli.md) covers `run`
and `aot` in depth.
