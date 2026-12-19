# Relaxed SIMD's deterministic profile is the text's, and production computes only the text's results

*Ruled 2026-12-09 on #91 ([the owner's rulings](https://github.com/contour-terminal/isoline/issues/91#issuecomment-7566428289))
and on #120's review ([the review and its rulings](https://github.com/contour-terminal/isoline/pull/120#issuecomment-7566628289));
applied by #120.*

**Ruling:** any deterministic execution Isoline offers (Deterministic mode, the cross-host determinism goldens)
computes the wg-3.0 text's deterministic profile, every relaxed parameter at 0, which is
`RelaxedChoicePolicy::deterministic()`, derived from the parameter value `RelaxedChoiceTable` records for each
choice: unfused `relaxed_madd` and `relaxed_nmadd` (choice 1), signed and saturating dot products (choice 2),
choice 0 elsewhere; D14's choice numbering stays, choice 0 being `numerics::`' kernels; and no production row
selects a choice that is no result of the normative text (both dot products' choice 0, `_add_s`'s choice 3,
`vpdpbusd`'s unsaturated sum) or a policy that takes one parameter at two values — **why:** the normative text
(`document/core/exec/numerics.rst`, §Relaxed Operations: "in the deterministic profile, every parameter is
prescribed to be 0"; `document/core/appendix/profiles.rst`, §Deterministic Profile) defines the profile, and
its parameters are global per program; the spec's reference interpreter and Wasmtime's deterministic profile
fuse `madd` and wrap or sum the dot products exactly, which the text's profile does not, and which no spec test
tells apart — **cost if wrong:** Deterministic mode computes, on `madd` operands whose product is inexact and on
dot-product lanes of two −128 · −128 pairs, results Wasmtime's deterministic profile does not, so a
Wasmtime-compared determinism golden differs there; the text, not Wasmtime, is what conformance is judged
against.

## Amends

- **D14** (Relaxed SIMD). "Deterministic mode = the `numerics::` Wasmtime-deterministic profile" and "choice 0
  is the deterministic profile" become: choice 0 is `numerics::`' kernels; Deterministic mode computes
  `RelaxedChoicePolicy::deterministic()`. Its unfused `madd` needs no FMA, so D14's `VectorFusedMultiplyAdd`
  stub for Deterministic mode without `Fma` is moot. Every production row names a choice with a parameter
  value, and each lowering policy passes `checkNormative()`, which Tasks 23 and 26 `static_assert`.
- **D23**'s `vpdpbusd` row (Task 23b) may not compute choice 3; a VNNI row needs a sequence that saturates each
  pair sum (the finding, [`2026-12-09-relaxed-simd-choices-against-the-text.md`](2026-12-09-relaxed-simd-choices-against-the-text.md)).

## What is left

#120 adds the policy, the column it is derived from, the check and the tests. The interpreter and `numerics::`'
kernels still compute choice 0 in Deterministic mode (fused `madd`, wrapping dot products), as do the
reference's defaults (`ReferenceInterpreter()`, `referenceParticipant()`), so that lane 1 keeps comparing like
with like; moving Deterministic mode to `deterministic()` changes those kernels and the reference's default
together, with the relaxed lowerings (Tasks 23 and 26).
