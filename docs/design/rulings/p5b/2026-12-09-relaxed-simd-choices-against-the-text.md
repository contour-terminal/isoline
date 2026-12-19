# Relaxed SIMD's choices against the wg-3.0 text

*Found 2026-12-09 on #91 (Task 19, Step 0); recorded by the pull request that closes #91.*

**Finding:** the normative wg-3.0 text allows `relaxed_trunc_*_u`'s 0xFFFFFFFF for NaN and out-of-range lanes,
but not `relaxed_dot_i8x16_i7x16_add_s`'s unsaturated `vpdpbusd` result, which only the proposal's overview
and the spec tests allow; and Isoline's choice 0 is not the text's deterministic profile for relaxed `madd`,
`nmadd` and the two dot products — **why:** `document/core/exec/numerics.rst` at `wg-3.0` defines
`relaxed_trunc_u` as `relaxed(R_trunc_u)[trunc_sat_u(z), R]`, with `R` unconstrained, but defines
`RELAXED_DOT` (and through it `RELAXED_DOT_ADD`) with `ivdotsat`, every pair sum saturated to i16, `R_idot`
choosing only whether the second operand extends signed or unsigned; its deterministic profile is
`R = 0` everywhere, an unfused `madd` and a saturating dot product, where Wasmtime's deterministic profile,
the spec's own reference interpreter (`interpreter/exec/v128.ml`) and Isoline's `numerics::` kernels fuse,
and wrap or sum exactly — **cost if wrong:** if the overview and the spec tests (`relaxed_dot_product.wast`
accepts −66047, `vpdpbusd`'s result) are the text that counts, D23's `vpdpbusd` row is dropped for nothing;
if the normative text counts and the row is kept, a production `relaxed_dot_i8x16_i7x16_add_s` computes a
result the specification does not allow, which no spec test catches.

## What follows

The owner ruled on both points on #91 (2026-12-09), and the #120 review verified the normative text; the
rulings are [`2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md`](2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md)
(D14) and [`2026-12-09-lane-2-vector-nan-lanes-need-a-canonical-reference.md`](2026-12-09-lane-2-vector-nan-lanes-need-a-canonical-reference.md)
(D21).

- **D23's `i32x4.relaxed_dot_i8x16_i7x16_add_s` row** (`vpdpbusd`, Task 23b) may not compute choice 3, the
  unsaturated sum: the normative text always saturates each pair sum, so choice 3 stays numbered, citing the
  overview and the spec tests, with no parameter value of the text, and no production row may select it. A VNNI
  row needs a sequence that saturates as the text says. Nor may a production row select choice 0 of either dot
  product, which wraps (`_s`) or sums exactly (`_add_s`) and matches no single `R_idot`.
- **D23's `relaxed_trunc_f32x4_u` and `relaxed_trunc_f64x2_u_zero` rows** (`vcvttps2udq`, `vcvttpd2udq`)
  stand: choice 1 of each, `R_trunc_u = 1`.
- **Choice 0** keeps D14's numbering: Isoline's `numerics::` kernels bit for bit, which Wasmtime
  (`relaxed-simd-deterministic`) and the reference interpreter compute. It is not the text's deterministic
  profile. That profile is `RelaxedChoicePolicy::deterministic()`, derived from each choice's parameter value
  (`RelaxedChoiceTable`): choice 1 of `madd` and `nmadd` (unfused), choice 2 of both dot products (signed,
  saturating), choice 0 elsewhere. Any deterministic execution Isoline offers computes it.

The transcription, operator by operator with its citations and parameter values, is
`src/isoline/numerics/RelaxedResults.hpp`.
