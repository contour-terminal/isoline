# Lane 2 tolerates a vector NaN lane only where the reference's is canonical

*Ruled 2026-12-09 on #120's review ([the review and its rulings](https://github.com/contour-terminal/isoline/pull/120#issuecomment-7566628289)),
for #91; applied by #120.*

**Ruling:** in lane 2, a difference in a `v128` result or global is `NanPayload` only when, under the f32x4 or
the f64x2 view, every lane that differs is a NaN on both sides and the expected (reference) lane is a canonical
NaN, of either sign; any other difference is a `Finding` — **why:** under the f32x4 view an i32x4 lane of −1
against −2, or an i16x8 lane wrong in its low half beneath a high half in −128…−1, is a NaN on both sides, so the
rule of D21 as written passed integer differences as NaN payloads; a NaN a production lowering may leave as the
CPU made it is one an operation made, which the reference makes canonical, while a non-canonical NaN in the
reference came from a constant, a load or an argument and keeps its bits in every engine — **cost if wrong:** if
the reference ever leaves a non-canonical NaN where the text lets an operation give any NaN (it canonicalizes
every NaN an operation makes), a production NaN in that lane is reported as a finding when it is none; it shows
as a lane-2 finding whose only differing lanes are NaNs on both sides, and is triaged as such.

## Amends

- **D21** (the fuzz campaign gates each PR's merge), *Lane 2 on V128 values*: "a difference is `NanPayload`
  only if, under the f32x4 or f64x2 view, every differing lane is NaN on both sides" gains "and the reference's
  lane is a canonical NaN (either sign)". `tests/differential/Comparison.cpp`'s `agreeUpToNanValues()`
  implements it; `Comparison.vectorNanLanesOnlyAreNanPayload` holds the two rows above.
