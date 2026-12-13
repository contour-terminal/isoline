# Cells callgrind cannot count are counted by Intel SDE

*Ruled 2026-12-13 on #104 (owner: "Use SDE instruction counts when callgrind does not fit"); applied by the
pull request of branch `docs/p5b-ruling-sde-icount`.*

**Ruling:** a single-agent cell is judged by instruction count (D20) with callgrind
(`scripts/benchmark.py instructions`) wherever callgrind can execute both sides. Where it cannot, chiefly
D28's AVX-512-tier cells (valgrind does not decode EVEX), both Isoline and Wasmtime are counted by Intel SDE's
`sde64 -icount` (the SDE pinned by Task 0a), on the same guest, the same inputs and the same features, and
the cell passes on D20's rule applied to those counts. Wall clock on the reference machine is published
beside it as the Wasmtime standing, and decides nothing — **why:** an instruction count is what D20 judges
single-agent cells by, and it is deterministic, so a cell's verdict does not depend on machine load or on
the A/A spread that wall clock needs. SDE is the counter that runs EVEX code on any host. Counting both
runtimes with the same tool keeps the ratio like for like — **cost if wrong:** instruction count does not
weigh what AVX-512 changes most, such as port pressure, frequency licences and the latency of one EVEX
instruction against several VEX ones. A row could then win on count yet lose on time. That would show as an
AVX-512-tier cell passing by count while the published wall clock is behind Wasmtime by more than its
spread. Such a cell gets a follow-up issue, and the method is revisited if that becomes the rule.

## How a cell is counted

- **Tool per cell:** callgrind where it runs both sides (every arm64 cell on Linux, every AVX2-tier and
  scalar x86-64 cell). SDE for the cells it does not: the AVX-512 tier.
- **Like for like:** the two sides of one cell are always counted by the same tool. A callgrind count is
  never compared with an SDE count.
- **Scope of the count:** the counted region is the guest's run, as for callgrind. Instantiation and
  compilation are excluded the same way `scripts/benchmark.py instructions` excludes them.
- **SDE's CPU model:** it runs with the reference machine's feature set, so that both runtimes pick the
  AVX-512 code they pick there.
