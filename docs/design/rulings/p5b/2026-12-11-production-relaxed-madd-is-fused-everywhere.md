# Production relaxed `madd` and `nmadd` are fused on every target, through a stub below x86-64's FMA tier

*Ruled 2026-12-11 on #90; applied by #210.*

**Ruling:** production `relaxed_madd` and `relaxed_nmadd` compute fused (choice 0, `R_fmadd = 1`) on every
target; on x86-64 below the FMA tier, Task 20 lowers them through the leaf stub `VectorFusedMultiplyAdd`, never
through a `*_production` row that the CPU's selection may compute unfused — **why:** Production mode then
computes one result on every CPU, the same on every host, as the determinism goal of the earlier relaxed SIMD
rulings wants, and x86-64 CPUs without FMA are rare — **cost if wrong:** `madd` and `nmadd` are slower on
x86-64 CPUs without FMA (a stub call per vector operation, where a fast unfused sequence was possible); should
those CPUs matter, an unfused `*_production` row for them is the fallback, at the price of Production results
that differ between CPUs.

## What it changes

- `FusedMultiplyAdd*`, the IR's production operations for `madd` and `nmadd` (#210), stay fused on every target:
  the arm64 lowering (`fmla`/`fmls`) and the x86-64 FMA tier compute it in one instruction, and Task 20 gives the
  tiers below FMA the `VectorFusedMultiplyAdd` stub.
- The stub, moot for Deterministic mode since
  [`2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md`](2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md),
  serves Production mode below the FMA tier instead.

## Amends

- **D14** (Relaxed SIMD): x86-64 without `Fma` uses `VectorFusedMultiplyAdd` in Production mode.
