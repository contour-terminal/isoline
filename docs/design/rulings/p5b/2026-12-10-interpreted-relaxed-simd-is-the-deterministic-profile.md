# Interpreted relaxed SIMD computes the text's deterministic profile, `madd` and `nmadd` unfused too

*Ruled 2026-12-10 on #124; applied by #146.*

**Ruling:** the interpreter and `numerics::`' kernels compute `RelaxedChoicePolicy::deterministic()` for every
relaxed SIMD operator, in both execution modes: the dot products signed and saturating (choice 2), which #124
requires, and `relaxed_madd` and `relaxed_nmadd` unfused (choice 1), where fused (choice 0) would also be a
result of the text; the reference interpreter's default follows, and compiled code where the profile is not
selected may still compute fused `madd` — **why:** interpreted execution then matches the text's deterministic
profile for every relaxed operator, not only for those where the other result is no result of the text, which
the cross-host determinism goal wants: an interpreted run computes what Deterministic mode does on every host,
and a lane-1 comparison between the interpreter and compiled Deterministic code compares one profile; fused is
permitted (`R_fmadd = 1`), so this is a choice of determinism, not a correctness fix — **cost if wrong:**
interpreted `madd` and `nmadd` round twice where Wasmtime and the spec's reference interpreter round once, so on
operands whose product is inexact an interpreted result differs from theirs in the last bit; no spec test tells
the two apart (`relaxed_madd_nmadd.wast` accepts both), and a lane that compares against Wasmtime does so on
`RelaxedOperands::Unambiguous`, which avoids those operands.

## What it changes

- The kernels SimdKernels.hpp gives the relaxed operators evaluate `deterministic()`'s choice of
  `numerics/RelaxedResults.hpp`, so the choice comes from `RelaxedChoiceTable`'s parameter column, as the
  profile does; no relaxed kernel is written twice. Choice 0 keeps D14's numbering, but it is no longer
  `numerics::`' kernels: it is the spec's reference interpreter's and Wasmtime's deterministic profile,
  `RelaxedChoicePolicy::wasmtimeDeterministic()` (the name `simdKernels()` had in #120).
- This applies, for the interpreter, `numerics::` and the reference's default, the *What is left* of
  [`2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md`](2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md);
  the relaxed lowerings (Tasks 23 and 26) are still to follow it.

## Amends

- **D14** (Relaxed SIMD). Choice 0 is the spec's reference interpreter's and Wasmtime's deterministic profile,
  not `numerics::`' kernels, which compute `deterministic()`.
