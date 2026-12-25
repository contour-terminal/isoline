# Mutation testing

How to measure whether the tests would notice a wrong line, with [Mull](https://github.com/mull-project/mull):
it compiles mutants of chosen files (a `<` made `<=`, a call's result replaced, a condition made constant),
runs the tests against each, and reports the mutants no test failed on — the *survivors*. A survivor is a
test gap, an equivalent mutant (one that cannot change behaviour), or a line only a test outside the run
judges. Each is triaged: a new test, or a comment at the site saying why it survives.

Mutation runs are not part of CI: one takes half an hour for one file. They are run when a file's tests are
written or reworked, and the score and its triage go into the pull request.

## The arm64 atomic lowering, with the tests that execute it

`compiler/arm64/LoweringAtomics.cpp` emits the LL/SC loops and the LSE instructions and verifies the exclusive
pairs (`verifyExclusivePairs()`). Its tests are host-run (selection, encoding, the exclusive-pair verifier, guard-mode
fault sites) and executing (the `Arm64Target.*`, compiled spec and threads cases, which skip off arm64). The
executing ones need an arm64 host: natively on Apple silicon (below), or on Linux x86-64 under `qemu-aarch64` with
the cross tree of [cross-compiling.md](cross-compiling.md) — a route not yet run (isoline#112).

### Tools

Mull 0.40.0 is pinned in `scripts/tools.lock` (`mull`: `mull-runner`; `mull-ir-frontend`: the LLVM 23 plugin),
fetched and checked by `python3 -I scripts/fetch-tools.py --tool mull` and `--tool mull-ir-frontend`. Only
aarch64-macos is pinned: Mull's Linux releases are packages, not archives. The compiler must be the LLVM major the
plugin was built for, 23 (Homebrew's `llvm@23`, 23.1.6 here); Apple Clang cannot load it.

### Run

```sh
cat > mull.yml <<'EOF'
mutators:
  - cxx_all
includePaths:
  - '.*/compiler/arm64/LoweringAtomics\.cpp'
timeout: 120000
EOF
export MULL_CONFIG=$PWD/mull.yml
cmake --preset macos-clang -B out/mull \
    -DCMAKE_C_COMPILER=/opt/homebrew/opt/llvm@23/bin/clang \
    -DCMAKE_CXX_COMPILER=/opt/homebrew/opt/llvm@23/bin/clang++ \
    -DCMAKE_CXX_FLAGS="-fpass-plugin=<mull>/lib/mull-ir-frontend-23 -g -grecord-command-line \
        -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST" \
    -DISOLINE_WERROR=OFF -DISOLINE_CLANG_TIDY=OFF -DUSE_COMPILER_CACHE=OFF
cmake --build out/mull --target isoline_test
mull-runner --workers 6 --reporters IDE out/mull/src/isoline/isoline_test -- \
    "Arm64*" "~[.]" "~Arm64Target.compilesEveryGuestUnderEveryAbiAndMode" "~*AtEveryQuestion," \
    "Verifier.*" "~[.]," "Immediates.*" "~[.]," "BranchLayout.*" "~[.]," "Threads.*" "~[.]"
```

Run `cmake` from the checkout being measured: a preset configures the source tree of the current directory,
whatever `-B` names. `ISOLINE_WERROR=OFF` because the instrumented build warns where a plain one does not.

**Turn the compiler cache off.** With `USE_COMPILER_CACHE` on (the default), `cmake/portable/CompileCache.cmake`
compiles through `pace-cc` and adds `-fdebug-prefix-map=<source>=../..`. Mull then records every mutant's file as
`/../../src/…`, its path and git-diff filters drop every one of them, and the run reports 100 % having run no mutant
at all. `-DUSE_COMPILER_CACHE=OFF` keeps the paths absolute. A score with no mutant executed is this, not a
perfect suite: check the mutant count first.

**Harden the standard library.** A mutant that reads an empty `std::optional` or indexes past a span is killed
only where the library checks the access: libstdc++ 15 and later assert in unoptimized builds, macOS's libc++
does not unless `_LIBCPP_HARDENING_MODE` asks it to. Without it, such a mutant survives as if it were
equivalent; P21b's run on Linux killed 119 of 121 where an unhardened macOS run of the same file killed 117. On an
M1 Max, `--workers 6` runs the 121 mutants in about 35 minutes.

**What the selection leaves out, and why:**

- `Contract.*`: those cases abort by design, and each needs a process of its own. A mutant only they judge (a
  precondition's bound) survives the run and is triaged as such.
- The hidden `[.]` cases (`Arm64Hostile.*` weight classes, `BranchLayout.isLinearPerPass`) and the two
  cancellation sweeps: about 1,450 s per mutant, none of it atomics.

**Two Catch2 pitfalls:**

- A `~` exclusion binds only to the comma group it is in. `"A.*,B.*,~C"` runs everything except `C` — the
  whole suite. Each group is its own argument, its exclusions after it.
- A space inside one argument is part of the test name: `"A.* ~B"` as one argument matches nothing.

### Score

**Master `36917730`, before this triage, libc++ unhardened** (2026-12-10): 117 of 121 mutants killed (96.7 %). The
four survivors and their triage:

| Site | Mutant | Triage |
| --- | --- | --- |
| `exclusiveRoleOfWord` | `mnemonic ? exclusiveRoleOf(*mnemonic) : Outside` → always the first | Not equivalent: it reads an empty `optional`, and `Verifier.refusesSpillInsideExclusivePair`'s "a word of no row inside a pair" kills it wherever optional access is checked (hardened libc++, libstdc++ 15). It survived only for the unhardened library. Rewritten as `mnemonicOfWord(word).transform(exclusiveRoleOf).value_or(Outside)` anyway, which reads more plainly and leaves nothing to dereference. |
| the compare-exchange's `b.eq` | `std::to_underlying(ConditionCode::Equal)` → `0` | Equivalent: `eq` is condition 0, as the comment there says. |
| `atomicOperationForms` | `index < AtomicOperationTable.size()` → `<=` | Inside `ISOLINE_PRECONDITION`: killed by the `Contract.Arm64Atomics.*` death tests, outside the run. A comment at the site says so. |
| `verifyExclusivePairs` | `nearestExit && …` → `true && …` | **Test gap.** A pair with an exit, then a pair without one: the closed pair's reset exit was read stale. New section "a compare-exchange loop, then a loop with no exit", which kills it (and a dropped `nearestExit.reset()`). |

P21b's host-only run (x86-64 with libstdc++, without the executing tests) killed 119 of 121; its triage is in #107.

## The unwinder and the stack maps (P5b-b)

`execution/Unwinder.cpp` walks compiled frames for a thrown exception and `compiler/StackMaps.cpp` builds the site
tables and stack maps it reads ([compiler.md](compiler.md#exception-handling-p5b-b)). The tools and the build are
those above; the configuration names the two files, and the run selects the tests that build tables or unwind, the
executing ones included (they run natively on Apple silicon):

```sh
cat > mull.yml <<'YML'
mutators:
  - cxx_all
includePaths:
  - '.*/execution/Unwinder\.cpp'
  - '.*/compiler/StackMaps\.cpp'
timeout: 120000
YML
export MULL_CONFIG=$PWD/mull.yml    # read by the instrumented compile too: export it before building
# configure and build out/mull as above, then:
mull-runner --workers 5 --reporters IDE out/mull/src/isoline/isoline_test -- \
    "Unwind.*" "~[.]," "UnwindExecuted.*" "~[.]," "StackMaps.*" "~[.]," "CompiledRoots.*" "~[.]," \
    "Arm64Exceptions.*" "~[.]," "FrameWalker.*" "~[.]," "RuntimeStubs.*" "~[.]," "CacheRoundTrip.*" "~[.]," \
    "Structure.*" "~[.]," "Arm64TailCall.*" "~[.]"
```

`MULL_CONFIG` must be set while the instrumented tree compiles, not only when the runner runs: a build without it
mutates every file (`Mull cannot find config`), and has to be cleaned and built again.

### Score

**P5b Task 17's branch, before this triage, libc++ hardened** (2026-12-11, an M1 Max, `--workers 5`, 33 minutes): 127 of 150
mutants killed (84.7 %). The 23 survivors:

| Site | Mutants | Triage |
| --- | --- | --- |
| `buildExceptionTables`: `handlerBases` sized `functions.size()` | → 42 | **Test gap.** No test built more than 42 functions' handlers. `StackMaps.handlersRebasedAcrossManyFunctions` (50) kills it. |
| `buildExceptionTables`: a parent rebased `handlerBase + parent` | `+` → `-` | **Test gap.** Every rebased parent was 0. The same test's grandchild has parent 1. |
| `buildExceptionTables`: `slots > maxStackMapSlots` | `>` → `>=` | **Test gap.** Nothing built at the cap exactly. `StackMaps.sortedAndDeterministic` now does. |
| `findExceptionSite`: `found == sites.end()` | → `false` | **Test gap.** Past the end it read whatever followed. `StackMaps.outOfLineSlowPathFindsItsMap` now searches a span whose next element is a site of the address searched. |
| `unwind`: the trap of a pass over a try_table's labels, over a clause, and over a frame without sites | `!passing`/`!left` → `false` (3) | **Test gap.** Only a frame's own item had ended a walk with a trap. `Unwind.interruptOnEveryKindOfItemTraps` lands the poll on each. |
| `unwind`: `gate.commit(stepsLeft)` on a trap, a catch and an uncaught end | removed (3) | Equivalent: an Unwind poll charges no step (`PollSiteTable`), so the countdown is `reload()`'s throughout and the commit writes back what the store holds. It stays for a row that would charge. |
| `contextOf`: `word` initialized to 0 | → 1 | Equivalent: `memcpy` overwrites all of it. |
| `deliverCaught`: the cell count | `payload.size()` → 0, `handsReference` → `false` | Read only by its `ISOLINE_INVARIANT` (`coverHostScratch()` sizes every tag's payload plus one). |
| `buildExceptionTables`, `appendRootSlots`, `frameOf`, `resumeIn`, `leave`, the handler walk | `<` → `<=`, `>=` → `>`, `<=` → `<` (10) | Inside a `Require` or `ISOLINE_INVARIANT`: only a contract test judges them (`Contract.Unwind.landingPadWithinItsSite` the landing pad's), outside the run. A slot past 32 bits needs a frame `FrameTooLarge` refuses. |

With the new tests, each of the seven test gaps fails its test when it is applied by hand.
