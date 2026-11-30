# Contributing to Isoline

Thank you for your interest in Isoline. This page says how a change gets in, and what it must bring with it.

## Proposing a change

- **Open an issue first** for anything non-trivial — a feature, a behaviour change, a new API, a larger
  refactor — so the design can be agreed before the code is written. Typo fixes and small, obvious bug fixes
  can go straight to a pull request.
- **Open a pull request against `master`.** Keep it focused on one concern, and describe what it changes
  and why; reference the issue it addresses.
- **Review and CI gate the merge.** A maintainer reviews every pull request, and the
  [Build](.github/workflows/build.yml) workflow — every platform, compiler and sanitizer lane, clang-tidy,
  formatting and the coverage ratchet — must be green.
- **Pull requests land as merge commits**, never squashed, so keep the branch's history clean: a few
  semantic commits, rebased onto the latest `master` rather than merging `master` in.

Security issues are the exception: **never report a vulnerability in a public issue.** Follow
[SECURITY.md](SECURITY.md) instead.

## Coding standard

The coding standard is written down once, and these files are the source of truth:

- [AGENT.md](AGENT.md) (also read as [CLAUDE.md](CLAUDE.md)) — the C++23 guidelines and design principles:
  `std::expected` for fallible APIs, `enum class` over `bool`, dependency injection, configuration at
  construction, data-driven design, and the project layout.
- [.clang-format](.clang-format) — formatting; run `clang-format` (version 22, as CI uses) on every changed
  C++ file.
- [.clang-tidy](.clang-tidy) — naming and static analysis; it runs as part of the `clang-*` preset builds.
- [.editorconfig](.editorconfig) — whitespace and line endings for every other file.

**The build is warning-free, and a warning is a build break:** every preset compiles with `-Werror`.
Fix the cause of a warning or clang-tidy diagnostic; do not silence it.

## Test policy

This is a rule, not a recommendation:

- **New functionality lands with tests** in the same pull request.
- **A bug fix lands with a regression test** that fails without the fix.
- **The coverage ratchet must not drop.** [coverage-baseline.txt](coverage-baseline.txt) holds the line and
  branch coverage of every file under `src/isoline/`; CI fails a change that lowers any of them. When a
  change raises coverage, raise the baseline with it (`scripts/coverage-check.py <coverage.json> coverage-baseline.txt --update`).

Tests use Catch2 v3 and run through CTest. The official WebAssembly spec suites run as part of it
([docs/conformance.md](docs/conformance.md)).

## Building and testing

Every preset is defined in [CMakePresets.json](CMakePresets.json) and builds into `out/<preset>/`. The
default development build is Clang, Debug, with AddressSanitizer, UndefinedBehaviorSanitizer and clang-tidy:

```sh
cmake --preset clang-asan
cmake --build --preset clang-asan
ctest --preset clang-asan
```

Run a single test case with `out/clang-asan/src/isoline/isoline_test "TestName"`.

Other presets, each with a matching build and test preset:

| Preset | What it is for |
|---|---|
| `clang-tsan` | ThreadSanitizer, for anything that touches threads or interrupts |
| `clang-release` | optimized build |
| `clang-coverage` | the coverage report and ratchet (see below) |
| `gcc-debug`, `gcc-release` | GCC |
| `macos-clang` | Apple Clang |
| `msvc-debug` | MSVC, from a Visual Studio Developer Command Prompt |
| `clangcl-cross-debug`, `clang-aarch64-cross` | Windows x64 and arm64 from Linux, tests under wine and qemu-user ([docs/cross-compiling.md](docs/cross-compiling.md)) |

To check the coverage ratchet locally, as CI does:

```sh
cmake --preset clang-coverage && cmake --build --preset clang-coverage
ctest --preset clang-coverage
cmake --build --preset clang-coverage --target isoline_coverage_check
```

## Fuzzing and sanitizers

The ASan and UBSan build is the default one above, and `clang-tsan` covers data races. Fuzzing — the
libFuzzer targets, the differential fuzzer that checks every engine against the reference interpreter, and
how a finding is replayed and committed as a regression input — is described in
[docs/fuzzing.md](docs/fuzzing.md), with its own `clang-fuzz` and `clang-fuzz-asan` presets.

## Commit messages

Use [Conventional Commits](https://www.conventionalcommits.org/) as the history does —
`type(scope): summary`, for example `fix(runtime): check the stored null form on decode` or
`test(guests): run JavaScript (QuickJS) on every engine` — with a body that explains why when the subject
alone does not.

Every commit carries a [Developer Certificate of Origin](https://developercertificate.org/) sign-off
(`git commit -s`):

```text
Signed-off-by: Your Name <you@example.com>
```

By signing off you certify that you wrote the change, or otherwise have the right to submit it under the
project's license, [Apache 2.0](LICENSE).
