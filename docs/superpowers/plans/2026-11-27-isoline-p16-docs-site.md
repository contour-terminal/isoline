# Isoline P16: Documentation Site Implementation Plan

> **2026-11-27 naming ruling:** interpreter/ → reference/, fastinterpreter/ → interpreter/, ExecutionEngine::Fast → Interpreter (P4 Task 15b).

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Publish Isoline's user documentation as GitHub Pages at `https://contour-terminal.github.io/isoline/`. The site is written for real people. It says exactly what each feature does and does not do, and it cannot drift from the code:
- every C++, C, CMake and CLI example on it is a file that CI compiles and runs;
- every build or maintainer command on it is checked against the presets, scripts, options and labels it names;
- the CLI reference is generated from the tool's own rows;
- every public declaration carries a doc comment.

**Architecture:** The site follows core-cpp's shape:
- MkDocs Material with `mkdocs build --strict`;
- Doxygen writing the API reference into `site/api/`;
- a `docs.yml` workflow that only builds on pull requests, and builds then deploys on pushes to master.

It adds four things core-cpp does not have:
- **Compiled examples.** These live under `examples/`, one CTest each (label `docs-examples`), checked against golden output. A page shows a file, or one marked section of it, through `pymdownx.snippets`.
- **An allow-list fence lint.** Every code fence on a page must be one of:
  - an include of a tested example or a checked command file;
  - a fence inside a registered generated block;
  - a listed prose language with a listed kind of source.
- **One registry of generated blocks.** Each block sits between `<!-- name:begin/end -->` markers.
- **A built-site checker.** It crawls `site/` after MkDocs and Doxygen have both written it, and checks links, fragments, reachability, API names and the published version.

**Tech Stack:**
- MkDocs 1.6.1, mkdocs-material 9.7.7, pymdown-extensions 10.21.3 and pygments 2.20.0. These are core-cpp's `origin/master` pins. Every transitive dependency is locked with hashes.
- Doxygen as a pinned release binary through P18's `scripts/fetch-tools.py`.
- Python 3 (`-I`, stdlib only at run time).
- CMake ≥ 3.25 and Catch2 v3, as on master.
- Clang's JSON AST through P18's `scripts/check-module-exports.py`.
- GitHub Actions: `actions/checkout@v7`, `actions/setup-python@v7`, `actions/upload-pages-artifact@v5` and `actions/deploy-pages@v5`, as core-cpp now uses.

**Spec:** `/home/christianparpart/projects/contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`. It has no documentation section; its user-visible facts are the pages' sources:
- §4 non-goals;
- §5 scope;
- §7 contract (limits, interrupts);
- §10 performance;
- §12 platform risks;
- §13 CLI and WASI permissions;
- §14 the cache threat model.

The binding row is P16 of `/home/christianparpart/projects/contour/docs/superpowers/plans/2026-11-25-isoline-roadmap.md` (owner ruling, 2026-11-26). Three interfaces this plan honours come from `2026-11-26-isoline-p15b-hardening-release.md`:
- D11, page ownership;
- D19, the readiness row (`mkdocs build --strict`, `ctest -L docs-examples`, "the site serves this version");
- D20, which publishes `docs/announcements/1.0.md` as `news/1.0`.

The cross-plan contracts this plan imposes on other phases are written in `2026-11-25-isoline-roadmap-crossplan-notes.md` ("P16 contracts"). Design review: `2026-11-27-isoline-p16-review.md`, resolved at the end of this file. Model: `/home/christianparpart/projects/core-cpp`; read it, never change it.

## Amendments (2026-12-21)

> These amend the plan below; where they disagree, they win.

- **A1 Typed calls first** (the owner, 2026-12-21, relayed by the macOS session). Every page and example that calls
  between guest and host shows the **typed** API first: `makeTypedHostFunction<R(Args...)>(callable)` for host
  functions, `TypedFunction::bind` for guest exports (#408, #416/#422). The generic API (`Value`/`HostFunction`
  spans, `Instance::call`) follows, presented for what only it does: signatures known only at run time, and
  reference types. *Why:* typed calls are easier to read and maintain, not only faster. Tasks 3, 6 and 7's
  examples (`HelloAdd`, `HostFunction`, `ReentrantHost`, `CallTraps`, …) are written typed first; a page that
  shows a generic call says why the typed one does not fit there. The macOS session's `docs/website-typed-calls`
  already rewrites `examples/website/*.cpp`, `examples/hello` and `docs/embedding.md`'s opening this way.
- **A2 #403 shipped part of this plan** (`docs(website)`, merged 2026-12-18, before P16 started). P16 builds on it
  instead of re-creating it:
  - **Site:** `mkdocs.yml` and a `website/` source tree (`index.md`, `get-started.md`, `embedding.md`,
    `command-line.md`, assets), not the `docs/` tree this plan assumes. Task 1 keeps #403's layout and adds what it
    lacks: the hashed `docs/requirements.txt`, the version-stamp hook (D1), `docs.yml`'s build/deploy split, and
    `--strict`.
  - **Compiled examples:** `examples/website/` already compiles and runs `first_call`, `host_function`, `errors`,
    `fastest_engine`, `limits` and `taste` against `*.expected.txt` (`CheckOutput.cmake`). Task 3's harness
    (`cmake/IsolineDocExamples.cmake`, label `docs-examples`) generalizes that one rather than adding a second;
    `examples/website/` moves under it or is registered through it, one CTest per example either way.
  - **CLI transcripts:** `examples/website/cli/*.console` (`aot`, `convert`, `run`, `trap`) with
    `check-transcript.py` cover the shape of Task 10's `run-transcript.py`; Task 10 extends that checker (fixtures,
    the env printer, regenerated guests) instead of writing a parallel one.
  - **Getting started and embedding:** `website/get-started.md` and `website/embedding.md` are the seed of Task 6's
    `getting-started/first-embed.md` and `embedding/host-functions.md`/`errors.md`; Task 6 splits and extends them
    (typed first, A1).
  - **Still open, untouched by #403:** the API reference and public-surface tooling (Task 2), the fence lint and
    generated-block registry (Task 4), the built-site checker (Task 5), Task 7's pages, all of P16a2 (Tasks 8–9)
    and the parts after them.
  - When P16 starts, its first step re-reads #403 and the then-current `examples/website/` and adjusts each task's
    **Files** list to these points before any code.

## Global Constraints

- **Three PRs, all on `contour-terminal/isoline`** (controller ruling 2026-11-27: the same shape as P17a/P17b, plus a follow-up):
  - **P16a**, Tasks 1–7: branch `feature/docs-site`, worktree `~/projects/isoline-p16`, from `origin/master` now.
    - Tasks 1 and 3–7 start now.
    - Task 2 waits on P18's merge (its `fetch-tools.py` rewrite, and the surface visitor I4 asks of it). P16a therefore merges after P18.
  - **P16a2**, Tasks 8–11: branch `feature/docs-site-reference`, after P16a. It is gated on P18, P10 and p17a's StoreOptions (PR #9).
  - **P16b**, Tasks 12–18: branch `feature/docs-site-pages`, after P16a2. Each task starts once its phase has merged.
  - For every branch: rebase, never merge; fetch and rebase before every push; never push to master. This plan file is local and untracked.
- **Site configuration follows core-cpp.**
  - `site_url: https://contour-terminal.github.io/isoline/`, `edit_uri: edit/master/docs/`, theme `material` with core-cpp's feature and palette list.
  - `validation:` is core-cpp's block plus `links.anchors: warn`.
  - `exclude_docs:` covers `superpowers/`, `requirements.*`, `Doxyfile`, `doxygen-surface.cfg`, `hooks/`, `snippets/`, `announcements/`, `generated-blocks.txt` and `site-unreachable.txt`.
  - The API reference is at `/api/`, and nav links it by the absolute URL `https://contour-terminal.github.io/isoline/api/`. `check-site.py` maps the `site_url` prefix to the local `site/`.
  - Plugins: `search` only. One built-in MkDocs hook is allowed, `docs/hooks/isoline.py`, which imports only the stdlib at module level.
- **No new runtime or build dependency.** The docs toolchain is used only by `docs.yml`, the `docs` lane of `build.yml`, and the opt-in CTests.
  - **Python dependencies are fully locked.** `docs/requirements.in` holds the four top-level pins. `docs/requirements.txt` is generated once by a maintainer with `pip-compile --generate-hashes`; pip-tools is not a dependency, and the header comment names the command.
  - Every transitive package is pinned with `--hash=sha256:` for every file of that version on PyPI, so Fedora's and Ubuntu's Python wheels both verify.
  - Installs everywhere use `pip install --require-hashes --no-deps -r docs/requirements.txt`.
  - CTest `docs-requirements-hashed` refuses any line without `==` and a hash.
- **The fence rule (C1).** On every page under `docs/` (outside `superpowers/`), each fence must fit one of these classes. This covers fences written with ``` or ~~~, at any indentation, and nested in admonitions, `details` or tabs:
  1. **Example:** only `--8<--` lines, whose paths are in the examples manifest (Task 3).
  2. **Command:** a `sh`/`console` fence that includes `docs/snippets/commands/<name>.sh`. The file is **checked, not run** (controller ruling): every `--preset`, `scripts/…` path, `-D` cache option and `-L`/`-LE` label it names must exist.
  3. **Generated:** a fence between the markers of a row in `docs/generated-blocks.txt`.
  4. **Prose language:** a row of `ProseFences` (`text` → a golden `*.expected` or a generated file; `json` → a golden; `wit` → a guest's `.wit` in the manifest).

  Any other info string, and a fence with none, is refused. README sections included into pages are expanded and judged as page text. The README's own fences are compared with the sections they copy (Task 4). The lint is switched on in Task 4, which converts every fence that exists then.
- **"Public" (C2, one definition).** The public surface is P18's module surface plus the targets of `isoline::api`'s using-declarations.
  - `isoline::config` is public; it lives in the generated `VersionConfig.hpp`, which is rendered from `.in` for Doxygen.
  - `src/isoline/cli/` is excluded.
  - **`isoline::text` is internal (ruling, 2026-11-27).** Adding a P18 module row for it later makes it public, and the generated surface follows without a P16 edit.
- **Examples are exemplary.**
  - They include only public headers: each P18 module row's global-module-fragment includes, plus `isoline.h`/`wasm.h` and the standard library.
  - They build with the library warning and clang-tidy policy (`isoline_apply_target_policy(<target>)`).
  - They check every fallible call.
  - They run in a fresh temporary directory holding only their declared data.
  - They are bounded: a finite guest, or a timed interrupt with a deadline.
- **Generated blocks are data.** `docs/generated-blocks.txt` has the columns `block page owner generator`:
  - `owner` is the CTest that checks the block;
  - `generator` is a command, or `-` for blocks that their owner checks itself (`conformance-doc-current`: `exclusions`, `text-skips`; `PublishedLimits_test`: `limits`, `poll-sites`).
  - `scripts/check-generated-blocks.py` runs the rows that have a generator.
  - Adding a block is adding a row.
- **Page ownership (P15b D11).** P16 owns the structure, prose and nav of `docs/performance.md`, `docs/benchmarks/methodology.md` and `docs/security-model.md`. P15b owns the blocks between their markers: `benchmark` (P4's existing name, adopted), `security-facts` and `tiers`.
- **Exact prose.** Each page opens with what it covers and what it does not. A claim names the engine, platform or feature row it holds for, and the test, table or spec row behind it.
  - Existing `docs/*.md` content is included or linked, never copied. `docs/embedding.md` stays the contract page, and guide pages link its anchors.
- **Data-driven:** these are all table rows:
  - fence classes, prose languages and command checks;
  - the public-include set, generated blocks and reachability exemptions;
  - JavaScript link sources and the transcript environment;
  - doc-source registrations and nav sections.
- **Zero warnings** (`-Werror`, `/W4 /WX`) on examples, clang-tidy included. No `NOLINT` and no `#pragma` mutes. Doxygen runs with `WARN_AS_ERROR = FAIL_ON_WARNINGS`.
- **Gates (owner, 2026-11-26).**
  - **Every task:**
    - the full `clang-asan` suite;
    - clang-tidy (in the build);
    - `/usr/bin/clang-format` (22) and `editorconfig-checker`;
    - the **docs gate**:
      1. `python3 -m venv out/docs-venv && out/docs-venv/bin/pip install --require-hashes --no-deps -r docs/requirements.txt`;
      2. `mkdocs build --strict`;
      3. `doxygen docs/Doxyfile` with the binary `python3 -I scripts/fetch-tools.py --tool doxygen` prints;
      4. `python3 -I scripts/check-site.py site`;
      5. `ctest --preset clang-asan -L docs`, configured with `-DISOLINE_DOCS_PYTHON=out/docs-venv/bin/python -DISOLINE_DOXYGEN=<path>`.
  - **Tasks 3, 7, 11, 14, 17 and 18:** `gcc-debug` and `clang-coverage`.
  - **Tasks 3, 6, 7, 10, 11, 12, 13, 14, 15 and 18:** `clangcl-cross-debug` (wine) and `clang-aarch64-cross` (qemu, `QEMU_CPU=max`), each running `ctest -L docs-examples`.
  - CI runs everything on every dispatch.
- Build (niced, serialized): `unset CONTOUR_PANE CONTOUR_DAEMON CONTOUR_MUX; flock -o ~/.cache/isoline-build.lock nice -n 19 ionice -c 3 cmake --build --preset clang-asan -j4`.
- **CTest labels:**
  - `docs-examples`: every example and transcript. P15b's readiness row runs this label.
  - `lint` plus `docs`: every docs lint and selftest.
  - `threading`: in addition, on examples that start threads.
  - Python tests run as `${Python3_EXECUTABLE} -I` by path, as on master.
- **CI** has two docs paths:
  - `build.yml` gains a required `docs` lane (ubuntu-24.04, `clang-release`). It installs the hashed venv and the pinned Doxygen, sets `ISOLINE_DOCS_PYTHON`/`ISOLINE_DOXYGEN`, and runs `ctest -L docs` and `ctest -L docs-examples`. Without it, the required workflow would never build the site.
  - `docs.yml` is path-filtered and never required, as in core-cpp. Dispatch `build.yml` with `gh workflow run build.yml --ref <branch>`.
- Checklist `/home/christianparpart/projects/contour/docs/superpowers/plans/isoline-brief-checklist.md` applies. Break every lint rule once on purpose and report each mutation. Scratch files go under the worktree's `out/` or `.superpowers/`.
- **Commits:** Conventional Commits ending with `Signed-off-by: Christian Parpart <christian@parpart.family>` and no other trailers. A fix to pre-existing code is its own front commit.

## Decisions

- **D1 One site from master with a version stamp until 1.0** (controller ruling 2026-11-27). P16a may deploy the 0.x site, marked pre-1.0 on every page.
  - The hook does four things:
    - `on_config` puts the version into `config.copyright`, so it shows in the footer;
    - `on_page_markdown` replaces `<!-- isoline-version -->` on the home page;
    - `on_post_build` writes `site/version.json` = `{"version", "commit"}`;
    - `commit` comes from `GITHUB_SHA`, else `git rev-parse HEAD`, else `"unknown"`, so P15b's archive check builds without `.git`.
  - `check-site.py --live <url> --expect-version <v>` is P15b's "the site serves this version" command.
  - *Deferred:* whether 1.0 gets a frozen copy is an owner question at 1.0, costing one task then.
  - *Rejected for now:* `mike`, which needs a plugin and a `gh-pages` branch.
- **D2 Includes, not copies.**
  - Code is shown with `--8<-- "examples/embedding/HelloAdd.cpp:readme-body"`, using sections `// --8<-- [start:x]` … `[end:x]`.
  - `pymdownx.snippets` is configured with `base_path: [".", "docs/snippets"]`, `check_paths: true` and `dedent_subsections: true`. Task 1 proves both options on the 10.21.3 pin, using a fixture MkDocs project under `scripts/testdata/mkdocs-snippets/`.
  - An unterminated section reads to the end of the file without an error, so the lint has a `section-unterminated` rule.
  - README sections reach pages through `<!-- --8<-- [start:mission] -->` comment markers.
  - Relative links inside included README sections are refused (`readme-section-relative-link`), because MkDocs would resolve them against the including page. Those sections use absolute site URLs.
- **D3 Guests are checked-in `.wasm` next to their `.wat`.** Pages show the text, and examples read the binary. The `.wasm` files come from the pinned `wasm-tools parse` (spec §15a: a test-only oracle) until P10 lands.
  - `docs-guests-current` compares **canonical forms now**: `wasm-tools print` of the checked-in `.wasm` against `wasm-tools print` of `wasm-tools parse <.wat>`.
  - Once P10's `compile` is on master (Task 10), it regenerates every `.wasm` with `isoline compile` and **compares bytes**.
  - *Rejected:* compiling guests at build time, which a cross tree would have to run under an emulator.
- **D4 The CLI reference is generated from the tool's rows, checked in, and diffed.**
  - `isoline_cli_reference <block>` (not installed) links `isoline_cli` and prints:
    - `cli-verbs` from `Verbs`;
    - `cli-options` from the option rows, with `--features` values from `FeatureChoices`;
    - `cli-exit-codes` from P10's `Refusals`.
  - **The owner of `cli-exit-codes` is P8 once it lands**: P8 Task 13 replaces `VerbRow`/`VerbOptions`/`Refusals` with `ExitCodes`, ports `Reference.cpp` in that commit, and its Task 17 generator replaces P16's row. Until then, P16 generates it.
  - *Rejected:* a hidden `--markdown` flag, and generating the reference inside `mkdocs build`.
- **D5 One surface walk, shared with P18** (P18 carry, cross-plan notes). A coordinated front commit in P18's `scripts/check-module-exports.py` exposes two things:
  - `walkSurface(manifest, clang, workDirectory, dumpSizeLimitBytes, visitor)`, which calls `visitor.onDeclaration(node, qualifiedName, header, isDefinition)` for every public declaration and `visitor.onUsingTarget(usingNode, targetNode)` for api's using-declarations;
  - an `AstIndex` (node id → node, redeclaration chains by `previousDecl`) kept alive for the visitor instead of deleted.

  P18's own `collectSurface` becomes one visitor over it. P16 adds two more:
  - `SurfaceFileVisitor` writes `docs/doxygen-surface.cfg`, a generated-blocks row: `INPUT` is the public headers plus the headers declaring using-targets plus the rendered `VersionConfig.hpp`, and `EXCLUDE_SYMBOLS` is the complement, every other name those headers declare in an internal namespace.
  - `CoverageVisitor` checks doc comments (Task 8).

  The member-kind table fails closed on unknown kinds.
  - *Rejected:* a second, independent AST walk, which would be two definitions of "public".
- **D6 The built-site checker is ours and stdlib only.**
  - `check-site.py` reads `href`/`src` from HTML, and `.html` string literals from the JavaScript link sources in the table `JsLinkSources` (`menudata.js`, `navtreedata.js`, `navtreeindex*.js`), because Doxygen's menus are built by script.
  - It checks files, fragments and reachability from `index.html`.
  - A row of `docs/site-unreachable.txt` that matches nothing is a finding.
  - `--tagfile site/api/isoline.tag` (Doxygen `GENERATE_TAGFILE`) checks that every `` `isoline::…` `` code span in a page names a tag entry. This is review M12: API names in prose cannot drift either.
  - `--external` runs weekly and on dispatch, never on PRs.
  - *Rejected:* lychee (a Rust binary) and linkchecker (unmaintained).
- **D7 Transcripts are run, with stdout and stderr compared separately.**
  - The format of `examples/cli/<name>.transcript`:
    - `$ isoline …` is a command, split with `shlex` and run without a shell;
    - the lines after it are the expected stdout;
    - a `[stderr]` line starts the expected stderr;
    - `[exit N]` gives a nonzero status;
    - `#` lines are comments or section markers;
    - `# fixture: <paths>` lists the data files.
  - The runner sets the environment from `TranscriptEnvironment` (OS → user-directory variables, all pointing into the temporary directory).
  - The table is **cross-checked, not trusted**. `docs_env_printer`, built for the target and run through the emulator, prints where `core::platform::cacheHome()` (and P8's `UserDirectoryRows` once landed) resolve under that environment. The selftest requires every path to lie inside the temporary directory, so wine's persistent prefix cannot hold the cache.
- **D8 Doc sources from other phases are rows, registered centrally.**
  - `isoline_register_doc_source(PATH <file> TEST <ctest> [CONDITION <cmake-condition> LANE <build.yml job>])` is called from the main `tests/CMakeLists.txt`, beside P18's install-test table, because `tests/consumer` is a standalone project.
  - A conditional row is accepted only if its `LANE` names a `build.yml` job that runs it; the lint reads the workflow.
  - P17a's upstream C examples, which force-include a prelude, are not shown on pages; Task 15 shows only its own C examples.
- **D9 Pages arrive with their phases.** `docs/embedding.md` stays one contract page. Internal design notes go under "Internals".
  - A phase that adds a `docs/*.md` after P16a adds its nav row and converts its fences (checklist line and cross-plan contract), because `--strict` refuses a page left out of nav.

## Page map (sources)

| Page (`docs/…`) | Nav | Source | Task | Waits on |
|---|---|---|---|---|
| `index.md` | Home | README `mission`, `why`, `suite` sections + version marker | 1 | — |
| `getting-started/building.md` | Getting started | README `building` section; `snippets/commands/build-*.sh` | 1 (commands: 4) | — |
| `cross-compiling.md`, `conformance.md` | Platforms / Reference | existing; their `sh` fences become command files | 1, 4 | — |
| `embedding.md` | Embedding (C++) → Contract | existing; its one `cpp` fence → `LifeCycle.cpp` | 1, 4 | — |
| `getting-started/first-embed.md` | Getting started | new; `examples/embedding/HelloAdd.cpp` (also README's example) | 6 | — |
| `embedding/{engines,host-functions,errors}.md` | Embedding (C++) | new; examples; anchors into `embedding.md` | 6 | — |
| `embedding/{limits,interrupts,memory,threads,determinism}.md` | Embedding (C++) | new; examples | 7 | — |
| `reference/api-names.md` | Reference | generated `api-names` block (api::X → its page) | 2 | P18 |
| `getting-started/cmake.md`, `modules.md` | Getting started / Embedding (C++) | P18 `tests/consumer/`, `docs/modules.md` | 9 | P18 |
| `embedding/limits.md` § overrides | Embedding (C++) | `StoreLimits.cpp:override` | 9 | p17a (PR #9) |
| `getting-started/cli.md`, `cli.md` | Getting started / CLI | transcripts; generated `cli-*` blocks | 10, 11 | P10 |
| `cache.md`, `cache/embedding.md` | AOT cache | P8 `docs/cache.md`; new embedder page | 12 | P8 |
| `components.md` | Components & WASI | new; P11 API; P12 async section | 13 | P11 (async: P12) |
| `wasi.md`, `wasi-coverage.md`, `wasi/permissions.md` | Components & WASI | P14 pages; new permissions page | 14 | P14 |
| `c-api.md` | Embedding (C) | P17 `docs/c-api.md`; own C examples | 15 | P17a (P17b) |
| `platforms.md`, `security-model.md` | Platforms / Security | README `platforms`; P7 `docs/platform.md`; spec §4, §7, §12–§14; `tiers`/`security-facts` blocks | 16 | P7, P8, P14; Tasks 12, 14 |
| `performance.md`, `benchmarks/methodology.md` | Performance | P4/P5 `docs/performance.md` (`benchmark` block); spec §10 | 17 | P14, P4/P5 harness |
| `stability.md`, `news/index.md` | Reference / News | P15b's page; news include pages for `announcements/*.md` | 18 | — |
| `internals/*` | Internals | `interpreter.md`, `compiler.md`, `fuzzing.md`, `design/*` | owning phase (D9) | owning phase |
| `/api/` | API reference | Doxygen over `doxygen-surface.cfg` | 2 | P18 |

## File structure

```
mkdocs.yml, docs/requirements.{in,txt}, docs/hooks/isoline.py (+ _test.py), docs/index.md       (1)
docs/getting-started/building.md, .github/workflows/docs.yml, build.yml (docs lane)              (1)
docs/Doxyfile, docs/doxygen-surface.cfg, docs/reference/api-names.md, scripts/docs-surface.py    (2)
scripts/tools.lock (doxygen rows)                                                                (2)
cmake/IsolineDocExamples.cmake, cmake/RunDocExample.cmake, examples/CMakeLists.txt               (3)
examples/guests/*.{wat,wasm}, examples/embedding/HelloAdd.{cpp,expected}                         (3)
scripts/check-docs-examples.py (+ _test.py, testdata/), scripts/check-generated-blocks.py (+ _test.py) (4)
docs/generated-blocks.txt, docs/snippets/commands/*.sh, examples/embedding/LifeCycle.*           (4)
scripts/check-site.py (+ _test.py, testdata/site/), docs/site-unreachable.txt                    (5)
docs/getting-started/first-embed.md, docs/embedding/*.md, examples/embedding/*                   (6, 7)
scripts/check-docs-coverage.py (+ _test.py, testdata/docs-coverage/)                             (8)
docs/getting-started/cmake.md, examples/embedding/StoreLimits.*                                  (9)
scripts/run-transcript.py (+ _test.py), tests/support/EnvPrinter.cpp, examples/cli/*.transcript  (10)
src/isoline/cli/Reference.{hpp,cpp}, Reference_test.cpp, ReferenceMain.cpp, docs/cli.md          (11)
docs/cache/embedding.md, docs/components.md, docs/wasi/permissions.md, examples/{cache,components,wasi,c}/* (12–15)
docs/platforms.md, docs/security-model.md, docs/benchmarks/methodology.md, docs/news/index.md    (16–18)
```

## Review Focus

1. **An example passes only because of the test tree.** It includes a non-public header, reads a build-tree path, or inherits the developer's environment. A reader who copies it should get a program that builds against the installed package. Task 3 runs examples from an empty temporary directory, and Task 4's `non-public-include` refuses the header.
2. **A section marker is renamed, unterminated or emptied, and the page silently shows nothing or the rest of the file.** The build should fail naming the page and section. Task 4's rules are `section-missing`, `section-empty` and `section-unterminated`.
3. **A phase renames a heading, and guide anchors die.** The reader should land on the paragraph the link names. MkDocs `anchors: warn` catches this, and so do `check-site.py`'s fragment checks over MkDocs and Doxygen pages. Task 5 has fixtures for both.
4. **A transcript touches the user's real cache, key or home, including inside wine's prefix.** Running docs tests should leave nothing outside the temporary directory. Task 10's `env-isolated` selftest and D7's target-built env printer cover this.
5. **The API reference shows internals, or hides re-exported types.** A reader would see `isoline::runtime` helpers, or miss the 50 types `api/Types.hpp` re-exports. The reference should show exactly D5's surface. Task 2's `docs-doxygen` asserts both directions, and Task 5's `internal-api-page` is judged against the same surface.

---

## Part A: P16a (branch `feature/docs-site`)

### Task 1: The site skeleton, the hashed lock, the version stamp and both workflows

**Waits on:** nothing.

**Files:**
- Create: `mkdocs.yml`, `docs/requirements.in`, `docs/requirements.txt` (hashed), `docs/hooks/isoline.py`, `docs/hooks/isoline_test.py`, `docs/index.md`, `docs/getting-started/building.md`, `.github/workflows/docs.yml`, `scripts/check-requirements-hashed.py` (+ `_test.py`), `scripts/testdata/mkdocs-snippets/` (fixture `mkdocs.yml` and pages).
- Modify: `README.md` (section markers only), `.github/workflows/build.yml` (the `docs` lane), `tests/CMakeLists.txt`.

**Interfaces:**
- Produces:
  - **Nav sections:** Home, Getting started, Embedding (C++), Embedding (C), AOT cache, Components & WASI, CLI, Platforms, Security, Performance, Reference, Internals, News, and API reference (the absolute URL).
  - **The hook:** `projectVersion(cmakeLists: str) -> str`, `commitId(environ: Mapping[str, str]) -> str`, `on_config`, `on_page_markdown`, `on_post_build` (D1).
  - **CTests** (labels `docs;lint`):
    - `docs-hook-selftest`;
    - `docs-requirements-hashed` with its selftest;
    - `docs-snippets-options`, which builds the fixture project and proves `check_paths` and `dedent_subsections` on the pin;
    - `docs-site-strict` (`<ISOLINE_DOCS_PYTHON> -m mkdocs build --strict --site-dir <build>/docs-site`), registered only when `ISOLINE_DOCS_PYTHON` imports `mkdocs`; otherwise configure prints the reason.
  - **README markers:** `mission`, `why`, `suite`, `building` and `platforms`.
  - **`docs.yml`:** core-cpp's workflow with:
    - the current action versions;
    - path filters covering `docs/**`, `mkdocs.yml`, `README.md`, `examples/**`, `src/isoline/**/*.hpp`, `src/isoline/cli/**` and `scripts/check-*.py`;
    - `schedule: weekly` running only the `links` job;
    - `deploy` only on `push` to master or `workflow_dispatch` on master, never on `schedule`.
- [ ] **Step 1: Failing tests.**
  - `test_version_from_project`: `project(isoline\n    VERSION 0.1.0` → `"0.1.0"`.
  - `test_missing_version_raises`.
  - `test_commit_prefers_github_sha`.
  - `test_commit_unknown_without_git`.
  - `test_version_json_written`.
  - `test_home_marker_replaced`.
  - `test_footer_carries_version`.
  - Hashed-lock selftest cases: an unpinned line, a pinned line without a hash, and a clean file.
  - `docs-snippets-options`: an indented section renders dedented; a missing file fails the build.
- [ ] **Step 2: Run** `ctest --preset clang-asan -L docs` → FAIL.
- [ ] **Step 3: Implement.** `index.md` and `building.md` are README section includes and connecting prose, marked pre-1.0. Nav takes `conformance.md`, `cross-compiling.md` and `embedding.md` as they are; their fences are converted in Task 4.
- [ ] **Step 4: Run** the docs gate → PASS. Mutations, each of which must fail:
  - leave a page out of nav;
  - link `embedding.md#no-such-heading`;
  - include a missing snippet file;
  - drop one hash from the lock;
  - give the deploy job a `schedule` trigger, which a workflow-structure assertion in the hook selftest must catch.
- [ ] **Step 5: Commit** `docs: a MkDocs site built strict from a hashed lock, stamped with the project version`.

### Task 2: The public surface, and the API reference from it

**Waits on:** P18 merged, including its `fetch-tools.py` rewrite (`--tool <name>`; `url`/`archive`/`executable`/`sha256` rows) and D5's front commit (`walkSurface`, `AstIndex`), which is a P18 carry.

**Files:** Create `docs/Doxyfile`, `scripts/docs-surface.py` (`SurfaceFileVisitor`, `ApiNamesVisitor`) with `_test.py` and `testdata/docs-surface/`, `docs/doxygen-surface.cfg` and `docs/reference/api-names.md`. Modify `scripts/tools.lock` (doxygen rows), `scripts/fetch-tools.py` (template `{versionWithUnderscores}`, because Doxygen's tags are `Release_1_x_y`), `docs/generated-blocks.txt` (rows `doxygen-surface` and `api-names`), `.github/workflows/docs.yml` and `build.yml`'s docs lane.

**Interfaces:**
- Consumes: P18's `readManifest`, `walkSurface` and `AstIndex` (D5).
- Produces:
  - **The Doxyfile** is core-cpp's, with these changes:
    - `@INCLUDE = docs/doxygen-surface.cfg`;
    - `HAVE_DOT = NO` (no graphviz);
    - `WARN_IF_UNDOCUMENTED = NO`, `WARN_IF_DOC_ERROR = YES`, `WARN_AS_ERROR = FAIL_ON_WARNINGS`;
    - `GENERATE_TAGFILE = site/api/isoline.tag`;
    - `PROJECT_NUMBER` from `ISOLINE_VERSION`.
  - **`docs-surface.py`:**
    - `--write` / `--check`;
    - renders `VersionConfig.hpp.in` into `out/docs/VersionConfig.hpp` with the project version;
    - writes the cfg (D5);
    - writes the `api-names` block, a table of each public qualified name and its Doxygen page, with re-exported names mapped to the target's page.
  - **CTests** (labels `docs;lint`):
    - `docs-surface-selftest`;
    - `docs-doxygen`, which runs `doxygen -` with the Doxyfile followed by `OUTPUT_DIRECTORY=<build>/docs-doxygen` on stdin, so it never writes into the tree. It is registered only when `ISOLINE_DOXYGEN` is set.
- [ ] **Step 1: Failing tests.**
  - `docs-doxygen` asserts:
    - `classisoline_1_1api_1_1Engine.html` and `classisoline_1_1api_1_1Store.html` exist;
    - the page of a re-exported runtime type (any `using runtime::…` target in `api/Types.hpp`) exists;
    - no page exists for a non-re-exported `isoline::runtime` declaration;
    - `isoline::config` has a page;
    - no page mentions `isoline::cli` or `isoline::text`.
  - Selftest fixtures:
    - `reexport-included`;
    - `internal-excluded`;
    - `config-rendered`;
    - `text-internal`;
    - `cli-excluded`.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.** Fix every doc error Doxygen reports, in front commits per header family.
- [ ] **Step 4: Run** → PASS. Mutations, each of which must fail:
  - misname a `@param`;
  - drop one using-target from the cfg (the re-export assertion);
  - classify `isoline::text` as public without a P18 row;
  - corrupt the pinned hash.
- [ ] **Step 5: Commit** `docs: the API reference over one definition of the public surface`.

### Task 3: The example harness, the guests and the first example

**Waits on:** nothing.

**Files:** Create `cmake/IsolineDocExamples.cmake`, `cmake/RunDocExample.cmake`, `examples/CMakeLists.txt`, `examples/guests/{add,loop}.{wat,wasm}`, `examples/embedding/HelloAdd.{cpp,expected}` and `tests/cmake/DocExampleHarness_test.cmake` with fixtures under `tests/cmake/doc-example/`. Modify `CMakeLists.txt` (`add_subdirectory(examples)` under `ISOLINE_TESTING`), `tests/CMakeLists.txt`.

**Interfaces:**
- Produces:
```cmake
isoline_add_doc_example(NAME <name> SOURCES <files> LIBRARIES <targets> [LANGUAGE CXX|C]
                        [DATA <files>] [ARGS <args>] EXPECTED <file> [EXIT <n>] [TIMEOUT <s>] [LABELS <extra>])
isoline_register_doc_source(PATH <file> TEST <ctest> [CONDITION <cmake-condition> LANE <build.yml job>])
```
  - Each example builds target `docs_example_<name>` and runs as CTest `docs-example-<name>` (label `docs-examples` plus `LABELS`). It goes through `CMAKE_CROSSCOMPILING_EMULATOR` on cross trees; `TIMEOUT` defaults to 30.
  - `EXPECTED` holds stdout. `<file>.stderr` holds stderr, if present. Each is compared separately, after `\r\n` → `\n`.
  - **The manifest** `${PROJECT_BINARY_DIR}/docs-examples-manifest.txt` has the columns `path ctest kind`, with kind `source|expected|data|guest-text|registered`.
  - **HelloAdd** is the README's example (M6). It uses the sections `readme-includes` and `readme-body`, the names `ReadmeExample_test.cpp` used, in snippet syntax, plus `main`. It loads `add.wasm`, calls `add(2, 3)`, and prints `add(2, 3) = 5`.
  - CTest `docs-guests-current` (labels `docs;lint`), registered when the pinned wasm-tools is available, compares canonical forms (D3).
- [ ] **Step 1: Failing tests.**
  - `DocExampleHarness_test.cmake` (labels `docs;lint`):
    - matching output → pass;
    - one line different → fail with a diff;
    - stderr different → fail;
    - wrong exit → fail;
    - `\r\n` → pass;
    - a read outside `DATA` → fail.
  - `docs-example-embedding-hello-add`.
  - `docs-guests-current` fixture: a `.wasm` from a different `.wat` → fail.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.** Each `.wasm` file's header comment names the command that produced it.
- [ ] **Step 4: Run** → PASS on `clang-asan`, `gcc-debug`, `clang-coverage`, wine and qemu. Mutations, each of which must fail:
  - change the golden output;
  - ignore `instantiate`'s error;
  - drop the `DATA` copy.
- [ ] **Step 5: Commit** `test(examples): documentation examples are compiled and run as tests`.

### Task 4: The fence lint, the generated-block registry, and every existing fence converted

**Waits on:** Task 3.

**Files:**
- Create: `scripts/check-docs-examples.py`, `scripts/check-docs-examples_test.py`, `scripts/testdata/docs-examples/<case>/`, `scripts/check-generated-blocks.py` (+ `_test.py`), `docs/generated-blocks.txt`, `docs/snippets/commands/*.sh` (one per existing command block in `conformance.md`, `cross-compiling.md`, README `building` and the README CLI block), `examples/embedding/LifeCycle.{cpp,expected}`.
- Modify: `docs/embedding.md` (its `cpp` fence → `LifeCycle.cpp:life-cycle`), `docs/conformance.md`, `docs/cross-compiling.md`, `README.md` (fences paired with `<!-- example: <path>#<sections> -->` or `<!-- command: <file> -->`; the sentence naming the example now names `examples/embedding/HelloAdd.cpp`), `tests/CMakeLists.txt`.
- Delete: `src/isoline/api/ReadmeExample_test.cpp`.

**Interfaces:**
- Produces:
  - **`check-docs-examples.py`** `--docs docs --readme README.md --manifest <path> --public-includes <file> --registry docs/generated-blocks.txt --presets CMakePresets.json --workflow .github/workflows/build.yml`. It reports findings as `<page>:<line>: <rule>: <detail>`.
  - **Its rules (table `Rules`):**
    - `fence-not-included`;
    - `fence-language-unknown`, `fence-language-missing`;
    - `include-untested`;
    - `section-missing`, `section-empty`, `section-unterminated`;
    - `orphan-example`;
    - `non-public-include`;
    - `readme-drift`: the fence must equal the named sections joined, after dedenting each section by its common leading whitespace;
    - `readme-section-relative-link`;
    - `command-unknown-preset`, `command-unknown-script`, `command-unknown-option`, `command-unknown-label`;
    - `doc-source-lane-missing` (D8);
    - `owned-block-missing`, for a P15b-owned marker removed from its page.
  - **The fence parser** handles ``` and ~~~, any indentation, and nesting inside `!!!`/`???` admonitions and `===` tabs. Classes come from the tables `FenceClasses` and `ProseFences`.
  - **`--public-includes`** is the union of each P18 module row's global-module-fragment includes, plus `isoline.h` once P17 has landed, written by CMake.
  - **`check-generated-blocks.py`** `--rows docs/generated-blocks.txt --bin-dir <dir> [--emulator …] [--update]`.
  - **The CTests** (labels `docs;lint`): `docs-examples-lint`, `check-docs-examples-selftest`, `generated-blocks-current` and `check-generated-blocks-selftest`.
- [ ] **Step 1: Failing tests.** One selftest case per rule, plus `clean`, `nested-admonition-fence`, `tilde-fence`, `indented-fence`, `generated-block-exempt` and `readme-section-expanded` (a README section included into a page holds a pasted `cpp` fence → `fence-not-included`).
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.** Convert every existing fence:
  - commands become `docs/snippets/commands/*.sh`;
  - the README taste and the embedding life cycle become example includes;
  - conformance's generated `text` blocks stay, exempt by registry rows.

  Then switch `docs-examples-lint` on.
- [ ] **Step 4: Run** → PASS. Mutations, each of which must fail:
  - paste a `cpp` fence into `index.md`;
  - add a fence with no info string;
  - add a `c++` fence;
  - rename `[start:readme-body]`;
  - delete `[end:readme-body]`;
  - include a `testing/` header in HelloAdd;
  - edit the README fence;
  - name `--preset clang-nope` in a command file.
- [ ] **Step 5: Commit** `docs: every fence is a tested include, a checked command or a generated block`.

### Task 5: The built-site checker

**Waits on:** Tasks 1, 2 and 4.

**Files:** Create `scripts/check-site.py`, `scripts/check-site_test.py`, `scripts/testdata/site/<case>/` and `docs/site-unreachable.txt`. Modify `.github/workflows/docs.yml` (a step after Doxygen; the `links` job), `build.yml`'s docs lane, `tests/CMakeLists.txt`.

**Interfaces:**
- Produces:
  - `check-site.py <site> [--site-url <url>] [--allow docs/site-unreachable.txt] [--surface docs/doxygen-surface.cfg] [--tagfile <file>] [--external] [--live <url> --expect-version <v>]`.
  - **Its findings:**
    - `broken-link`, `broken-fragment`;
    - `unreachable-page`, `stale-allow-row`;
    - `internal-api-page`: an `api/` page for a name outside the surface;
    - `unknown-api-name`;
    - `external-unreachable`;
    - `live-version-mismatch`.
  - CTest `check-site-selftest` (labels `docs;lint`). The real run is the docs gate and the docs lane, through `docs-site-check`, which needs `docs-site-strict` and `docs-doxygen` (`FIXTURES_REQUIRED`).
- [ ] **Step 1: Failing tests.** One fixture site per finding, plus:
  - `clean`;
  - `js-menu-link`: a page reachable only through `menudata.js` passes;
  - `site-url-absolute`: the nav's absolute `api/` link maps to the local file;
  - `live`: a local `http.server` on port 0, with a deadline.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.** Seed the allow-list only with paths the real build needs, each with its reason.
- [ ] **Step 4: Run** the docs gate → PASS. Mutations, each of which must fail:
  - delete a Doxygen page;
  - add an allow row matching nothing;
  - write `` `isoline::api::Engin` `` in a page;
  - drop a re-exported type from the surface.
- [ ] **Step 5: Commit** `docs: check every link, fragment, page and API name of the built site`.

### Task 6: Getting started and the first embedding guides

**Waits on:** Task 4.

**Files:** Create `docs/getting-started/first-embed.md`, `docs/embedding/{engines,host-functions,errors}.md` and `examples/embedding/{EngineChoice,HostFunction,ReentrantHost,LoadErrors,CallTraps}.{cpp,expected}` with their guests. Modify `mkdocs.yml`, `examples/CMakeLists.txt`.

**Interfaces:**
- Consumes: the API on master at task start (`Engine`, `EngineConfig`, `ExecutionEngine`, `Module`, `Store`, `Imports`, `makeHostFunction`, `LoadError`, `InstantiateError`, `CallError`). Read the headers; this list is not the API.
- [ ] **Step 1: Failing tests.** `docs-example-embedding-<name>`:
  - `EngineChoice`: runs `add(2, 3)` on every available `ExecutionEngine` and prints `every available engine returned 5`. The output is platform-independent; the program exits 1 on disagreement.
  - `HostFunction`: `env.log` prints its argument.
  - `ReentrantHost`: a host function calls back into the instance until `maxNestedInvocations`, and the refusal is printed.
  - `LoadErrors`: a truncated module, and one over a `LoadLimits` row.
  - `CallTraps`: `unreachable`, and a division by zero.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.** Write for a C++ developer who has never embedded a Wasm runtime. Every stated behaviour is shown by an example or stated by a contract anchor.
- [ ] **Step 4: Run** the full gate, wine and qemu, and the docs gate. Mutation: change `CallTraps`' golden.
- [ ] **Step 5: Commit** `docs: getting started and the first embedding guides`.

### Task 7: Limits, interrupts, memory, threads and determinism; end of P16a

**Waits on:** Task 6.

**Files:** Create `docs/embedding/{limits,interrupts,memory,threads,determinism}.md` and `examples/embedding/{MemoryCap,DeclinedGrow,InterruptLoop,CustomAllocator,StorePerThread,DeterministicNan}.{cpp,expected}`. Modify `mkdocs.yml`, `examples/CMakeLists.txt`.
- [ ] **Step 1: Failing tests.**
  - `MemoryCap`: `memory.grow` at the cap returns `-1` (`Refusal::Limit`). It runs under `ASAN_OPTIONS=hard_rss_limit_mb=4096`.
  - `DeclinedGrow`: the embedder's allocator declines (`Refusal::Embedder`), and the page shows `Engine::requiredGuardBytes()`. `Refusal::Guard` is shown only if it is on master at task start.
  - `InterruptLoop`: `loop.wasm` is interrupted from a second thread after 50 ms. The program has a 5 s deadline, after which it exits 2. Labels `docs-examples;threading`.
  - `CustomAllocator`: prints the bytes counted.
  - `StorePerThread`: two stores on two `std::thread`s, both joined. Labels `docs-examples;threading`.
  - `DeterministicNan`: the canonical NaN bits.

  `limits.md` has no override section until Task 9 (StoreOptions is p17a's).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.**
- [ ] **Step 4: Run** the full gate, `gcc-debug`, `clang-coverage`, `clang-tsan -L threading`, wine, qemu and the docs gate. Mutation: drop the interrupt; the example must exit 2 at its deadline.
- [ ] **Step 5: Commit** `docs: the embedding guides for limits, interrupts, memory, threads and determinism`.
- [ ] **Step 6: End of P16a.**
  - Run `/simplify` and `/code-review`; address every finding.
  - Open the PR.
  - After the merge and the owner's Pages setting, run `check-site.py --live https://contour-terminal.github.io/isoline --expect-version <master's version>` → 0.
  - Dispatch `links` once, and fix or allow-list (with reasons) what it reports.

---

## Part A2: P16a2 (branch `feature/docs-site-reference`, after P16a)

### Task 8: Docs coverage of the public C++ surface

**Waits on:** P16a and P18 (D5's visitor).

**Files:** Create `scripts/check-docs-coverage.py` (`CoverageVisitor`), `scripts/check-docs-coverage_test.py` and `scripts/testdata/docs-coverage/<case>/` (P18's fixture shape). Modify `tests/CMakeLists.txt`.

**Interfaces:**
- Produces:
  - `check-docs-coverage.py --manifest <module manifest> --clang <path>` reports `undocumented <qualified name> (declared in <header>:<line>)`.
  - CTest `docs-coverage-<module>` (labels `docs;lint`), registered beside `module-exports-<module>` under the same conditions.
  - **The rule:** each public declaration and each using-target needs a `FullComment` on **some** declaration in its redeclaration chain (`AstIndex`).
  - **The member-kind table** (fails closed):
    - needs a comment: `FieldDecl`, `CXXMethodDecl`, `CXXConstructorDecl`, nested `CXXRecordDecl`, `EnumConstantDecl`, `FriendDecl` (hidden friends);
    - exempt: `isImplicit`, `= default` and `= delete` members, `AccessSpecDecl`, `StaticAssertDecl`.
- [ ] **Step 1: Failing tests.** Cases:
  - `documented`;
  - `undocumented-function`;
  - `undocumented-member`;
  - `undocumented-enumerator`;
  - `forward-declaration-satisfied-by-definition`;
  - `each-overload-documented`;
  - `hidden-friend-needs-comment`;
  - `nested-record-members`;
  - `defaulted-member-exempt`;
  - `using-target-commented`;
  - `unknown-member-kind-refused`;
  - `internal-namespace-ignored`.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.** Document the findings on master in front commits per header family. Each comment says what the declaration does and does not do.
- [ ] **Step 4: Run** the gates. Mutations, each of which must fail:
  - delete `///` from `Store::instantiate`;
  - delete it from an `ExecutionEngine` enumerator;
  - exempt all methods.
- [ ] **Step 5: Commit** `docs: every public declaration carries a doc comment`.

### Task 9: The CMake and modules pages, and store-limit overrides

**Waits on:** P18 (`tests/consumer/`, `docs/modules.md`) and p17a's StoreOptions (PR #9).

**Files:** Create `docs/getting-started/cmake.md` and `examples/embedding/StoreLimits.{cpp,expected}`. Modify `docs/embedding.md` (its overrides fence, which arrives with p17a, → `StoreLimits.cpp:override`), `docs/embedding/limits.md`, `mkdocs.yml` (`modules.md`), and `tests/CMakeLists.txt`. The latter registers `IncludeConsumer.cpp` and the import consumer as `isoline_register_doc_source(… CONDITION <P18's install-test condition> LANE <job>)`.
- [ ] **Step 1: Failing tests.**
  - `docs-example-embedding-store-limits`: the override, and the trap at the raised limit.
  - The lint's `doc-source-lane-missing` against a fixture workflow.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** the gates. **Step 5: Commit** `docs: using Isoline from CMake and C++ modules; store-limit overrides`.

### Task 10: CLI transcripts and guests compiled by Isoline

**Waits on:** P10 merged.

**Files:** Create `scripts/run-transcript.py` (+ `_test.py`), `tests/support/EnvPrinter.cpp` (`docs_env_printer`), `examples/cli/{compile,disassemble,compile-error,features}.transcript` and `docs/getting-started/cli.md`. Modify `cmake/IsolineDocExamples.cmake` (`isoline_add_doc_transcript(NAME TRANSCRIPT FIXTURES)`), `examples/guests/*.wasm` (regenerated with `isoline compile`), the `docs-guests-current` registration (byte compare; D3), and `mkdocs.yml`.

**Interfaces:**
- Produces:
  - `run-transcript.py --tool <path> [--emulator …] --env-printer <path> --fixtures <dir> <file>`.
  - CTests `docs-transcript-<name>` (label `docs-examples`) and `run-transcript-selftest` (labels `docs;lint`).
  - The table `TranscriptEnvironment` (D7).
- [ ] **Step 1: Failing tests.** Selftest cases:
  - `pass`;
  - `stdout-mismatch`;
  - `stderr-mismatch`;
  - `wrong-exit`;
  - `non-isoline-command-refused`;
  - `deadline-kills` (60 s per command);
  - `env-isolated`: the env printer, through the emulator on cross trees, reports every user directory inside the temporary directory.

  `compile-error.transcript` shows `<input>:<line>:<column>: error:` on stderr and P10's exit code.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.**
- [ ] **Step 4: Run** the gates, wine and qemu included. Mutations, each of which must fail:
  - drop the Linux row of `TranscriptEnvironment`;
  - swap a stdout and a stderr line;
  - hand-edit one guest byte.
- [ ] **Step 5: Commit** `docs: CLI transcripts are run; guests are compiled by Isoline`.

### Task 11: The generated CLI reference; end of P16a2

**Waits on:** Task 10.

**Files:** Create `src/isoline/cli/Reference.hpp`, `Reference.cpp`, `Reference_test.cpp`, `ReferenceMain.cpp`, and `docs/cli.md` if P8 has not created it. Modify `src/isoline/cli/CMakeLists.txt` (`isoline_cli_reference`, not installed), `docs/generated-blocks.txt` (`cli-verbs`, `cli-options`, `cli-exit-codes`), `README.md` (its CLI block becomes `<!-- example: examples/cli/compile.transcript#page -->`), and `mkdocs.yml`.

**Interfaces:**
- Produces:
```cpp
namespace isoline::cli
{
/// The CLI reference as Markdown, generated from the tool's rows.
/// @param block One of ReferenceBlocks.
/// @return The block's Markdown ending in a newline, or the reason the name is unknown.
[[nodiscard]] std::expected<std::string, std::string> renderReferenceBlock(std::string_view block);

/// The block names renderReferenceBlock accepts: "cli-verbs", "cli-options", "cli-exit-codes".
inline constexpr auto ReferenceBlocks = std::to_array<std::string_view>({ /* rows */ });
} // namespace isoline::cli
```
  - The sources are `Verbs`, P10's option rows with `FeatureChoices` for `--features`, and `Refusals` for exit codes. D4 governs the hand-over to P8.
- [ ] **Step 1: Failing tests.**
  - `Reference.everyVerbListed`;
  - `Reference.everyOptionListed`, which also checks that every `FeatureChoices` value appears;
  - `Reference.everyRefusalListed`, with the name, exit code and meaning;
  - `Reference.unknownBlockRefused`;
  - `Reference.matchesHelp`: each verb's help is the same text `isoline --help` prints.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.**
- [ ] **Step 4: Run** the gates, including `gcc-debug`, `clang-coverage`, wine and qemu. Mutation: add a `Refusals` row without regenerating; `generated-blocks-current` must fail.
- [ ] **Step 5: Commit** `docs: the CLI reference is generated from the tool's rows`.
- [ ] **Step 6: End of P16a2.** Run `/simplify` and `/code-review`, open the PR, and run `--live` after the merge.

---

## Part B: P16b (branch `feature/docs-site-pages`, after P16a2)

Each task starts when its phase has merged. Task 16 needs Tasks 12 and 14, and Task 18 needs every other P16b task.

### Task 12: The AOT cache and its trust model

**Waits on:** P8 merged.

**Files:** Create `docs/cache/embedding.md`, `examples/cache/{SealAndVerify,RefusedTamper,KeyRotation}.{cpp,expected}` and `examples/cli/{aot-run,run-cached,run-foreign-object}.transcript`. Modify `mkdocs.yml` and `docs/generated-blocks.txt`: `cli-exit-codes` is now P8's generator, and the `cache-doc-current` envelope row becomes `generator -`.
- [ ] **Step 1: Failing tests.**
  - `SealAndVerify`, `RefusedTamper` (one flipped byte, refused by name, nothing executes) and `KeyRotation`, all in in-memory storage.
  - `run-foreign-object`: refused with P8 D15's `InputRefused` (126).
  - `docs-transcript-run-cache`: the host's real `cacheHome()` listing and mtime are unchanged.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.** The page states spec §14 exactly: both adversaries, the split-embedder versus CLI guarantee (rule 8), key custody, and that an unkeyed hash is not integrity. It links `cache.md`'s anchors.
- [ ] **Step 4: Run** the gates, wine and qemu included. Mutation: skip verification in `RefusedTamper`.
- [ ] **Step 5: Commit** `docs: the AOT cache, its trust model and how an embedder uses it`.

### Task 13: Components

**Waits on:** P11. The async section waits on P12; until then the page says "synchronous only; async arrives with P12".

**Files:** Create `docs/components.md` and `examples/components/{HostComponent,TypedHostFunction,Resources}.{cpp,expected}` plus component guests (`.wat`, `.wasm`, `.wit`). With P12, also create `AsyncCall`, which has deadlines. Modify `mkdocs.yml` (P11/P12 `design/*` under Internals).
- [ ] **Step 1: Failing tests.** One `docs-example-components-<name>` each. **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** the gates, wine and qemu included, and mutate one golden. **Step 5: Commit** `docs: hosting components`.

### Task 14: WASI 0.3 and its permission model

**Waits on:** P14a (local interfaces) and P14b (network, `serve`).

**Files:** Create `docs/wasi/permissions.md`, `examples/cli/{wasi-hello,wasi-dir-grant,wasi-dir-escape-refused,wasi-env-optin,wasi-key-dir-refused}.transcript` and `examples/wasi/EmbedWasiCommand.{cpp,expected}`. Modify `mkdocs.yml`, and `scripts/run-transcript.py` (a `server` kind, only if P14's `serve` prints its bound address: wait 10 s for it, send `# request:`, compare, then terminate with a 5 s deadline; otherwise `serve` is shown through an embedding example, and the page says so).
- [ ] **Step 1: Failing tests.**
  - The default grants;
  - a granted directory;
  - `..` and a symlink out of the grant, both refused;
  - environment variables only with the opt-in;
  - a grant covering the key directory, refused (spec §13).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** The page quotes §13's invariants verbatim and links the per-OS tests.
- [ ] **Step 4: Run** the gates, `gcc-debug`, `clang-coverage`, wine and qemu included. Mutation: grant the parent directory in `wasi-dir-escape-refused`.
- [ ] **Step 5: Commit** `docs: WASI 0.3 and its permission model`.

### Task 15: The C API

**Waits on:** P17a. The components and WASI sections wait on P17b.

**Files:** Create `examples/c/{IsolineHello,IsolineLimits}.{c,expected}`. Add `--c-header` mode with fixtures to `check-docs-coverage.py`. Modify `mkdocs.yml`; the `docs/Doxyfile` surface generator (adds `isoline.h`, `FILE_PATTERNS` gains `*.h`, and `wasm.h` stays excluded, because the page links upstream); and `--public-includes` (adds `isoline.h`).
- [ ] **Step 1: Failing tests.**
  - `docs-example-c-isoline-hello` and `docs-example-c-isoline-limits` (`LANGUAGE C`, C11).
  - `docs-coverage-c`: every `isoline_*` function, type and enumerator is documented. Cases: documented, undocumented function, undocumented enumerator.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement**, with front commits for findings. **Step 4: Run** the gates, wine included. **Step 5: Commit** `docs: the C API, with compiled examples`.

### Task 16: Platforms and the security model

**Waits on:** P7, P8 and P14 merged, and Tasks 12 and 14, which it links.

**Files:** Create `docs/platforms.md` and `docs/security-model.md`, each carrying a P15b-owned block (`tiers`, `security-facts`) with the body "published with 1.0 (P15b)". Modify `mkdocs.yml`.
- [ ] **Step 1: Failing test.** `owned-block-missing` fixtures for both pages.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement.**
  - `platforms.md`: the README `platforms` section; per-OS notes linked from `docs/platform.md`; which engine runs where (§15a).
  - `security-model.md`:
    - what a guest can and cannot reach (§4, §7);
    - platform hardening (§12);
    - WASI grants (§13, linking Task 14);
    - the cache (§14, linking Task 12);
    - what is out of scope;
    - reporting (`SECURITY.md` if present, else the advisory page).
- [ ] **Step 4: Run** the docs gate. **Step 5: Commit** `docs: platforms and the security model`.

### Task 17: Performance and benchmark methodology

**Waits on:** P14, and the P4/P5 harness behind `docs/performance.md`'s `benchmark` block.

**Files:** Modify `docs/performance.md` (structure around P4's `benchmark` block) and `mkdocs.yml`. Create `docs/benchmarks/methodology.md`.
- [ ] **Step 1: Failing test.** `owned-block-missing` for `benchmark`. Once P15b has landed `benchmarks/{suites,runners,pairings}.txt`, `methodology.md` must link them.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement**, from spec §10 and the harness as it stands:
  - the Contour gate (render ≤ Wasmtime × 1.02, the warm start);
  - equal-safety pairings and the hardware statement;
  - that hosted runners never produce numbers;
  - how to reproduce a number.

  No number is quoted that the `benchmark` block does not hold.
- [ ] **Step 4: Run** the docs gate, plus `gcc-debug` and `clang-coverage`. This task is on the gate list as a third task. **Step 5: Commit** `docs: how Isoline's performance is measured and published`.

### Task 18: News, reference slots and the readiness hand-off; end of P16b

**Waits on:** Tasks 12–17.

**Files:** Create `docs/news/index.md`. Modify `mkdocs.yml` (`stability.md` once P15b creates it; News), `docs/site-unreachable.txt` (reviewed).
- [ ] **Step 1: Failing test.** Rule `news-unlisted`: every `docs/announcements/<slug>.md` is included by a `news/<slug>.md` page that the index links. P15b's `1.0.md` then needs only its include page and nav row, which the finding names.
- [ ] **Step 2: Run** → FAIL with a fixture announcement.
- [ ] **Step 3: Implement.** Audit every `docs/*.md` against nav and `exclude_docs`, and run `--external`.
- [ ] **Step 4: Run** the full gate: `clang-asan`, `gcc-debug`, `clang-coverage`, wine, qemu, `-L docs`, `-L docs-examples`, and the docs gate.
- [ ] **Step 5: Commit** `docs: news and the reference pages P15b fills`.
- [ ] **Step 6: End of P16b.**
  - Run `/simplify` and `/code-review`, open the PR, and run `--live` after the merge.
  - Hand P15b the readiness command: `mkdocs build --strict && ctest -L docs-examples && check-site.py --live https://contour-terminal.github.io/isoline --expect-version <v>`.

---

## Dependencies at a glance

| PR | Task | Starts | Waits on |
|---|---|---|---|
| P16a | 1 Skeleton, lock, stamp, workflows | now | — |
| P16a | 2 Surface + Doxygen | after P18 | P18 (fetch-tools rewrite, D5 carry) |
| P16a | 3 Example harness | now | — |
| P16a | 4 Fence lint, registry, conversion | now | 3 |
| P16a | 5 Built-site checker | after 2 | 1, 2, 4 |
| P16a | 6 Getting started, embedding I | now | 4 |
| P16a | 7 Embedding II, end of P16a | now | 6 |
| P16a2 | 8 Docs coverage | after P16a | P18 |
| P16a2 | 9 CMake/modules, overrides | after P16a | P18, p17a PR #9 |
| P16a2 | 10 Transcripts, guests by Isoline | after P16a | P10 |
| P16a2 | 11 CLI reference | after 10 | P10 |
| P16b | 12 Cache | after P16a2 | P8 |
| P16b | 13 Components | after P16a2 | P11 (async: P12) |
| P16b | 14 WASI | after P16a2 | P14a/b |
| P16b | 15 C API | after P16a2 | P17a (P17b) |
| P16b | 16 Platforms, security | after 12, 14 | P7, P8, P14 |
| P16b | 17 Performance | after P16a2 | P14, P4/P5 harness |
| P16b | 18 News, readiness | after 12–17 | — |

## Rulings and owner actions

- Controller rulings (2026-11-27, cross-plan notes): one stamped site until 1.0; P16a may deploy the pre-1.0 site; the PR split; command blocks are checked, not run; `isoline::text` is internal; the `benchmark` marker is adopted; P8 owns `cli-exit-codes`.
- **Owner question at 1.0:** a frozen 1.0 copy of the site.
- **Owner action:** enable GitHub Pages ("GitHub Actions" source) on `contour-terminal/isoline` before Task 7's live check.

## Spec coverage

- Roadmap P16 row → Tasks 1–18, per the page map.
- "every example compiled and run in CI" → D2, D7, and Tasks 3, 4 and 10 (label `docs-examples`, run in the required `docs` lane).
- The Doxygen API reference → Tasks 2 and 8.
- `--strict` on every PR, publishing on master → Task 1.
- P15b D11 → Tasks 16 and 17. D19 → Tasks 5 and 18. D20 → Task 18.
- Spec §13 → Tasks 10, 11 and 14. §14 → Task 12. §10 → Task 17. §12 → Task 16.

## Plan review resolution (`2026-11-27-isoline-p16-review.md`)

- **C1** fixed:
  - (a) the command class, checked not run, is a ruling;
  - (b) a registry of generated blocks with exempt fences, including the existing four;
  - (c) README sections are expanded, and their relative links are refused;
  - (d) Task 4 converts every existing fence and switches the lint on.
- **C2** fixed: one definition of public (P18's surface plus using-targets), via D5's visitor. Also: a generated `doxygen-surface.cfg` row; `VersionConfig.hpp` rendered; `cli/` excluded; `isoline::text` internal by ruling; `internal-api-page` judged against the surface; the `api-names` block.
- **C3** fixed: the hashed full lock, `--require-hashes --no-deps` everywhere, and `docs-requirements-hashed`.
- **I1** fixed: P16a = Tasks 1–7 (old 1–5, 7 without `cmake.md`/`modules.md`, 8 without overrides). P16a2 = Tasks 8–11 (old 6 and 9, plus the split-off pages), gated on P18, P10 and p17a PR #9. Task 2 waits on P18's fetch-tools rewrite. **Consequence:** P16a merges after P18.
- **I2** fixed: an absolute `api/` nav URL mapped locally by `check-site.py`; README relative links refused in included sections; `announcements/` excluded.
- **I3** fixed: `JsLinkSources`, and `stale-allow-row` with its mutation.
- **I4** fixed: D5's coordinated front commit (a P18 carry in the cross-plan notes); a fail-closed member table; the four fixtures.
- **I5** fixed: an allow-list fence parser (tilde, indented, nested; empty info refused); `--public-includes` from P18's GMF rows plus `isoline.h`; a mutation per rule.
- **I6** fixed: `HAVE_DOT = NO`; `{versionWithUnderscores}`; the current action versions.
- **I7** fixed: the "P16 contracts" block in the cross-plan notes and the checklist line; the `benchmark` marker; P8 as the single owner of `cli-exit-codes`.
- **I8** fixed: D8's central rows with `CONDITION`/`LANE`, checked against `build.yml`; Task 15 shows only its own C examples.
- **I9** fixed: separate stdout and stderr; the target-built env printer cross-checks `TranscriptEnvironment` against `cacheHome()`/`UserDirectoryRows`, under wine too.
- **I10** fixed: canonical forms now, bytes once P10's `compile` is on master (Task 10).
- **I11** fixed: the required `docs` lane in `build.yml`; Tasks 6, 7, 12 and 13 (old 7, 8, 10, 11) are on the wine list.
- **M1** fixed: `section-unterminated`; `check_paths` is proven on the pin (`docs-snippets-options`). **M2** fixed: the fixture MkDocs project. **M3** fixed: both files are in `exclude_docs`. **M4** fixed: the hook mechanisms in D1. **M5** fixed: `doxygen -` with an output override; `*.h` in Task 15. **M6** fixed: HelloAdd is the README's example with `readme-*` sections; the README sentence is updated; the dedent rule is stated.
- **M7** fixed: `cli-exit-codes` from `Refusals`; `--features` from `FeatureChoices`; 126 from P8 D15. **M8** fixed: Task 16 depends on Tasks 12 and 14. **M9** fixed: the deploy triggers. **M10** fixed: Task 9 split (now 10 and 11); `check-generated-blocks.py` lands in Task 4.
- **M11** fixed: a platform-independent `EngineChoice`; `threading` labels; `DeclinedGrow` with `requiredGuardBytes`. **M12** fixed: the tagfile check. **M13** fixed: Task 17 is on the gate list.
