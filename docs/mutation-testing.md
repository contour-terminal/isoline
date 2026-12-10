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
pairs (`verifyExclusivePairs()`). Most of what judges it runs arm64 code — the `Arm64Target.*`, compiled spec
and threads cases — so the run must happen on an arm64 host: natively on Apple silicon (below), or on Linux
x86-64 under `qemu-aarch64` with the cross tree of [cross-compiling.md](cross-compiling.md).

### Tools

| Tool | Version | SHA-256 |
| --- | --- | --- |
| Mull, macOS arm64 (`Mull-0.39.1-macOS-aarch64-26.7.2.zip`: `mull-runner`, `mull-reporter`) | 0.39.1 | `2ffeb4d0d91199c4c7588b26f018e70a057b2fd784f01421bcbdea0592106e3b` |
| Mull for LLVM 23 (`Mull-23-0.39.1-LLVM-23.1.4-macOS-aarch64-26.7.2.zip`: `mull-ir-frontend-23`) | 0.39.1 | `73521db507f6483b01cb72a263f7c3079164b34c77a771fbc873d87df7ba04bd` |
| Mull extras (`Mull-Extras-23-0.39.1-LLVM-23.1.4-macOS-aarch64-26.7.2.zip`) | 0.39.1 | `912df1bf2476ae1e28d35429a3dc64190ee91b48493df936d86c9268f39b41fb` |
| Homebrew LLVM (`llvm@23`) | 23.1.6 | — |

The compiler must be the LLVM major the IR frontend plugin was built for (23); Apple Clang cannot load it.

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
    -DCMAKE_CXX_FLAGS="-fpass-plugin=<mull>/lib/mull-ir-frontend-23 -g -grecord-command-line" \
    -DISOLINE_WERROR=OFF -DISOLINE_CLANG_TIDY=OFF
cmake --build out/mull --target isoline_test
mull-runner --workers 6 --reporters IDE out/mull/src/isoline/isoline_test -- \
    "Arm64*" "~[.]" "~Arm64Target.compilesEveryGuestUnderEveryAbiAndMode" "~*AtEveryQuestion," \
    "Verifier.*" "~[.]," "Immediates.*" "~[.]," "BranchLayout.*" "~[.]," "Threads.*" "~[.]"
```

Run `cmake` from the checkout being measured: a preset configures the source tree of the current directory,
whatever `-B` names. `ISOLINE_WERROR=OFF` because the instrumented build warns where a plain one does not. On an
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

### Score (2026-12-10, master `36917730`)

117 of 121 mutants killed (96.7 %). The four survivors and their triage:

| Site | Mutant | Triage |
| --- | --- | --- |
| `exclusiveRoleOfWord` | `mnemonic ? exclusiveRoleOf(*mnemonic) : Outside` → always the first | Equivalent only through undefined behaviour: the empty `optional`'s payload read as a mnemonic whose role is `Outside`. Rewritten as `mnemonicOfWord(word).transform(exclusiveRoleOf).value_or(Outside)`, which has no dereference to mutate; `Verifier.refusesSpillInsideExclusivePair`'s "a word of no row inside a pair" pins the result. |
| the compare-exchange's `b.eq` | `std::to_underlying(ConditionCode::Equal)` → `0` | Equivalent: `eq` is condition 0, as the comment there says. |
| `atomicOperationForms` | `index < AtomicOperationTable.size()` → `<=` | Inside `ISOLINE_PRECONDITION`: judged by the `Contract.Arm64Atomics.*` death tests, outside the run. A comment at the site says so. |
| `verifyExclusivePairs` | `nearestExit && …` → `true && …` | **Test gap.** A pair with an exit, then a pair without one: the closed pair's reset exit was read stale. New section "a compare-exchange loop, then a loop with no exit". |

P21b's host-only run (x86-64, without the executing tests) killed 119 of 121; its triage is in #107.
