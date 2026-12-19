# The command-line tool: `aot` and `run`

`isoline` is a thin client of the library; the README has a tour of every verb, this page is the reference
for the two that use the compiled engine and its [cache](cache.md): `aot` compiles a module to an object, and
`run` runs a module or an object, keeping what it compiles.

```sh
isoline aot app.wasm -o app.isoline       # compile once, to an object sealed under the per-user key
isoline run app.isoline                   # load that code: no compile; runs _start
isoline run app.wasm                      # compile and cache the first time, load from the cache after
isoline run app.wasm --invoke add 2 3     # call an export with arguments, print its results
isoline run app.wasm --no-cache           # neither read nor write the cache
```

## `aot <input> -o <output> [options]`

Compiles one core module (a `.wasm`, or a `.wat` compiled first) with the compiled engine, its only engine,
and writes an object that `run` loads without compiling. The object records the engine it was made for (its
identity: features, mode, bounds checking, target architecture and CPU features), is sealed under the
per-user key, and runs only where that key is held and that build of `isoline` runs: an object is not a
portable executable. A cross-target `aot` is refused for that reason.

- `-o`, `--output <file>`: where to write it; required. It is written atomically, and a terminal is refused.
- `--engine compiled`: the only engine with objects. `interpreter` and `reference` are a command-line error
  (exit 125).
- `--bounds explicit|guard-pages` (default `explicit`), `--mode production|deterministic` (default
  `production`), `--cpu-features native|baseline` (default `native`), `--features all|wasm3` (default `all`):
  the engine the object is made for. `baseline` is the object that runs on any CPU of its architecture;
  `native` uses this CPU's features.

A component, an object, and a module whose object would pass 256 MiB are refused (exit 126). The key is
created on first use, only once a module has compiled.

## `run <input> [options] [-- arguments]`

Runs a module (`.wasm` or `.wat`) or an object (`.isoline`), calling `_start` (taking and returning nothing)
unless `--invoke <export>` names another; the arguments after the export are its parameters, written as the
text format writes constants. The options `--engine`, `--bounds`, `--mode`, `--cpu-features` and `--features`
are `aot`'s, with `--engine`'s default the compiled engine where the host has a code generator and the
interpreter elsewhere.

- **A module** on the compiled engine goes through the cache: the key is the module's hash, the engine's
  identity, this build and the key's holder, so a changed module, option, CPU feature a lowering reads, or build misses and
  compiles again. A hit loads the stored code without compiling; a miss compiles, stores and runs. `run`
  compiles at most one module, before any guest code runs.
- **An object** is run on the engine it records. The engine, mode, bounds and CPU features come from the
  object, and an option that disagrees (`--bounds explicit` for an object made with guard pages) is a
  command-line error (exit 125). Whether the host can run the object (its architecture, ABI, page size and
  CPU features) is checked before an engine is built; an object that fails any check, or was made under
  another key or by another build, or is damaged, is refused with exit 126 and says why, and every such
  refusal advises recompiling ("recompile it from the .wasm"; for another key, "made with another key:
  recompile it from the .wasm").
- **The interpreters** (`--engine interpreter|reference`) never touch the key or the cache.
- A module that imports anything is refused before it is compiled: `run` provides no host functions yet.
  An object that imports is refused the same way (exit 126, with the same words), once it has verified and
  loaded, since `aot` seals any module.
  A component is refused (it runs with WASI 0.3, not yet).
- Cache options: `--no-cache` neither reads nor writes; `--cache-dir <path>` names another directory (a
  relative path is taken below the working directory; a missing last component is created owner-only);
  `--cache-max-bytes <n>` is the size past which the least recently used entries go (default 268435456, 256
  MiB; at least 1). A cache that cannot be opened or written costs one `warning:` line, never the run. That
  includes a cache directory that is, or contains, the key directory (also by a link or a `..`): it is
  refused, and the run goes on uncached.

## Where the key and the cache live

| OS | Key (`cache.key`) | Cache |
| --- | --- | --- |
| Linux, FreeBSD | `$XDG_CONFIG_HOME/isoline`, else `~/.config/isoline` | `$XDG_CACHE_HOME/isoline`, else `~/.cache/isoline` |
| macOS | as Linux | `$XDG_CACHE_HOME/isoline` if set, else `~/Library/Caches/isoline` |
| Windows | `%LOCALAPPDATA%\isoline\key` | `%LOCALAPPDATA%\isoline\cache` |

A key that others can read or write, or that another user owns, is refused with its path and the reason; it
is never repaired. Deleting the key rotates it: the next use creates a new one, the entries made with the old
one are never looked up again (they stay until the size limit evicts them), and old objects are refused and
must be made again. [cache.md](cache.md#key-custody) has the details and the threat model.

## Exit status

The tool's own failures live in a band of their own, 125 to 127 (docker's convention), so that the codes
below the band are free for a guest's own exit status once `run` runs WASI commands. A guest that traps ends
`run` with status 3 until that mapping is defined. **From then on, the codes 0 to 124 belong to the guest**:
a trap will no longer be 3, and a guest status in 125 to 127 is the tool's to clamp or document. A failure of
the cache inside `run` never changes the exit status: it is one warning and the run goes on uncached.

The table is generated from the tool's own refusal rows (`cli::Refusals`) and checked against them by the
lint `cache-doc-current`:

<!-- generated:exit-codes -->
| Status | Refusal |
| --- | --- |
| 0 | none: the verb did what was asked |
| 125 | the command line is wrong |
| 125 | the output names the input |
| 125 | a binary would be written to a terminal |
| 125 | the input cannot be read |
| 125 | the output cannot be written |
| 125 | the host ran out of memory |
| 125 | the tool failed unexpectedly |
| 125 | the export cannot be called as asked |
| 126 | the input is too large |
| 126 | the text is malformed |
| 126 | the binary is malformed |
| 126 | the module is invalid |
| 126 | the module's text would be too large |
| 126 | a page size the text format cannot say |
| 126 | the engine cannot run the module |
| 126 | the input is a component, which run and aot do not take yet |
| 126 | the module imports what run does not provide |
| 127 | the input does not exist |
| 3 | the guest trapped |
| 126 | the input is an object, which aot does not take |
| 125 | the per-user key cannot be opened or is exposed |
| 126 | the module compiles to an object larger than an object may be |
<!-- /generated:exit-codes -->

The tool used to exit with 1 for a rejected input and 2 for a usage or I/O error; those are 126 and 125 now,
and a missing input file is 127.
