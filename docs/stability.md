# Stability

What a version of Isoline promises, and what it does not yet. The version is
[Semantic Versioning](https://semver.org/): `major.minor.patch`, and a pre-release label after a hyphen, as in
`1.0.0-beta.1`. `isoline --version` prints it, and `isoline::version()` returns it.

## Before 1.0.0: the betas

A beta of 1.0.0 (`1.0.0-beta.N`, then release candidates `1.0.0-rc.N`) is what 1.0.0 is meant to be, made public so
that embedders can try it before it is frozen. It promises less than 1.0.0 will:

| Surface | What a beta promises | What may still change before 1.0.0 |
|---|---|---|
| The C++ API (the headers of `isoline::core` and its companions, and module `isoline`; [the names](https://contour-terminal.github.io/isoline/reference/api-names/)) | Nothing is removed or changed without a changelog entry. | Names, signatures and types, where review or use shows a better shape. |
| The C ABI (`wasm.h`, `isoline.h`, the library `isoline_c`; [c-api.md](c-api.md)) | It is the candidate for 1.0.0, and `isoline_abi_compatible()` refuses a library of another ABI version. | Symbols and layouts, each change bumping the ABI version (`ISOLINE_ABI_VERSION`, [c-api.md](c-api.md#abi-stability)). It is frozen at 1.0.0. |
| The command line (`isoline`'s verbs, options and exit statuses; [cli.md](cli.md)) | What a script calls works the same way across betas, unless the changelog says otherwise. | Verbs, options and messages. |
| On-disk formats (the AOT cache and `.isoline` objects; [cache.md](cache.md)) | An object or a cache entry of another build is never loaded: it is a miss, and the module is compiled again. | The format, at any version: an object is valid only for the build that wrote it, before and after 1.0.0 ([cache.md](cache.md#the-build-identity)). |

Every change a beta makes to these surfaces is an entry in [CHANGELOG.md](../CHANGELOG.md), under the version that
makes it, and one that breaks code that compiled against the previous beta says so in its entry. There is no other
channel: what the changelog does not list has not changed.

The CMake package of a beta is found as `find_package(isoline 1.0)`, like that of 1.0.0.

## From 1.0.0: Semantic Versioning

From 1.0.0 on, the version says what changed:

- **A patch release** (1.0.1) fixes defects. It changes no API, ABI, command line or format that code relies on.
- **A minor release** (1.1.0) adds: new API, new C functions, new verbs and options. Code that compiled and linked
  against 1.0 compiles and links against 1.1 and behaves the same. The C ABI only grows: no symbol is removed and no
  layout a caller allocates changes.
- **A major release** (2.0.0) may break any of these, and the changelog lists every break with what to do instead.

The CMake package says the same: `find_package(isoline 1.0)` accepts every 1.x, and refuses 2.0. The C library's
name carries the ABI's major alone from 1.0.0 (`libisoline_c.so.1`).

What no version promises:

- **On-disk compatibility of compiled code.** The AOT cache and `.isoline` objects belong to the build that wrote
  them; a new version, even a patch release, compiles the module again ([cache.md](cache.md#the-build-identity)).
- **The internals.** What is not among
  [the API's names](https://contour-terminal.github.io/isoline/reference/api-names/) (what module `isoline` exports,
  and the companion libraries' headers) may change in any release, as may the layout of the source tree.
- **Messages.** The text of an error message or of the tool's output may change in any release; the error values
  and exit statuses are the API.
