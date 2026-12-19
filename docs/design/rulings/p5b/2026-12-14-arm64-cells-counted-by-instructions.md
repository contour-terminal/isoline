# arm64 cells are judged by callgrind instruction count

*Ruled 2026-12-14 by the owner; applied by the pull request of branch `ci/arm64-cells-icount`. It clarifies the
Rulings log's entry **2026-12-09, arm64 cells on Linux arm64 CI** in [the design](../../p5b-compiler-language-completion.md).*

**Ruling:** every arm64 P5b performance cell is judged by its callgrind instruction count on Linux arm64 CI
(`benchmark-arm64.yml`, `ubuntu-24.04-arm`), the way x86-64 cells are judged on the reference machine: D20's rule
applied to the two rows' instructions per kernel iteration (`scripts/benchmark.py instructions`), as D20 judges
single-agent cells. Wall clock on the same runner is published beside each cell and decides nothing — **why:** the
2026-12-09 ruling put arm64 cells on Linux arm64 CI *because anyone can reproduce it, and callgrind runs there*,
yet the cell gate decided them by wall clock, which on a shared runner depends on its neighbours and on an A/A
spread that leaves cells unmeasured. An instruction count is deterministic and is what x86-64's cells are judged
by, so both architectures are judged alike — **cost if wrong:** a count does not weigh what arm64 cores do with
the instructions (latency, dual issue, memory-level parallelism), so a row could win by count and lose by time.
That would show as a cell met by count while its published wall clock is behind Wasmtime by more than its A/A
spread; such a cell gets a follow-up issue, and the method is revisited if that becomes the rule.

## How it applies

- `scripts/benchmark.py`: each cell gate names the metric that decides it (`CellGate.metric`, a row of
  `CELL_METRICS`) and the machines whose measurement of it counts. Every P5b gate is decided by `instructions` on
  `aarch64`; `wall-clock` is published beside it. `instructions --cells GATE --json FILE` writes the counts,
  `gate --cells GATE --instructions FILE` decides by them.
- `.github/workflows/benchmark-arm64.yml` installs Valgrind, counts each gate's cells (*Count the cells*), times
  them as before (*Run the cells*, published), and gates on the counts (*Gate the cells*). The shootout bars are
  unchanged.
- Callgrind counts both rows of an arm64 cell, so no cell compares counts of two tools (the 2026-12-13 ruling's
  like-for-like rule, which already named callgrind for every arm64 cell on Linux).
