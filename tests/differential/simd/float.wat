;; Float SIMD: arithmetic, min and max (the IEEE and the pseudo forms), rounding, comparisons and conversions
;; of f32x4 and f64x2, on any operand bits. Each float result is canonicalized before it is returned
;; (NanPolicy::Canonicalize's rule, lane by lane), so that lane 2 compares the values exactly.
(module
  (func $canonicalF32 (param v128) (result v128)
    (v128.bitselect (local.get 0) (v128.const f32x4 nan nan nan nan) (f32x4.eq (local.get 0) (local.get 0))))
  (func $canonicalF64 (param v128) (result v128)
    (v128.bitselect (local.get 0) (v128.const f64x2 nan nan) (f64x2.eq (local.get 0) (local.get 0))))
  (func (export "f32x4Arith") (param v128 v128) (result v128)
    (call $canonicalF32
      (f32x4.add
        (f32x4.mul (local.get 0) (local.get 1))
        (f32x4.div (f32x4.sub (local.get 1) (local.get 0)) (f32x4.sqrt (f32x4.abs (local.get 0)))))))
  (func (export "f64x2Arith") (param v128 v128) (result v128)
    (call $canonicalF64
      (f64x2.sub
        (f64x2.div (local.get 0) (f64x2.neg (local.get 1)))
        (f64x2.mul (f64x2.sqrt (local.get 1)) (f64x2.add (local.get 0) (local.get 1))))))
  (func (export "f32x4MinMax") (param v128 v128) (result v128)
    (call $canonicalF32
      (f32x4.add
        (f32x4.min (local.get 0) (local.get 1))
        (f32x4.max (f32x4.pmin (local.get 1) (local.get 0)) (f32x4.pmax (local.get 0) (local.get 1))))))
  (func (export "f64x2MinMax") (param v128 v128) (result v128)
    (call $canonicalF64
      (f64x2.max
        (f64x2.min (local.get 0) (local.get 1))
        (f64x2.pmin (f64x2.pmax (local.get 1) (local.get 0)) (local.get 1)))))
  (func (export "pminSigns") (param f32 f32) (result v128)
    (call $canonicalF32
      (f32x4.pmax (f32x4.splat (local.get 0)) (f32x4.replace_lane 1 (f32x4.splat (local.get 1)) (f32.const -0)))))
  (func (export "rounding") (param v128 v128) (result v128)
    (v128.xor
      (call $canonicalF32 (f32x4.add (f32x4.ceil (local.get 0)) (f32x4.nearest (local.get 1))))
      (call $canonicalF64 (f64x2.sub (f64x2.floor (local.get 1)) (f64x2.trunc (local.get 0))))))
  (func (export "compare") (param v128 v128) (result v128)
    (v128.or
      (v128.xor (f32x4.lt (local.get 0) (local.get 1)) (f32x4.ge (local.get 1) (local.get 0)))
      (v128.and (f64x2.ne (local.get 0) (local.get 1)) (f64x2.le (local.get 0) (local.get 1)))))
  (func (export "toIntegers") (param v128 v128) (result v128)
    (i32x4.add
      (i32x4.add (i32x4.trunc_sat_f32x4_s (local.get 0)) (i32x4.trunc_sat_f32x4_u (local.get 1)))
      (i32x4.add (i32x4.trunc_sat_f64x2_s_zero (local.get 1)) (i32x4.trunc_sat_f64x2_u_zero (local.get 0)))))
  (func (export "fromIntegers") (param v128) (result v128)
    (v128.xor
      (f32x4.add (f32x4.convert_i32x4_s (local.get 0)) (f32x4.convert_i32x4_u (local.get 0)))
      (f64x2.sub (f64x2.convert_low_i32x4_s (local.get 0)) (f64x2.convert_low_i32x4_u (local.get 0)))))
  (func (export "promoteDemote") (param v128 v128) (result v128)
    (v128.xor
      (call $canonicalF64 (f64x2.promote_low_f32x4 (local.get 0)))
      (call $canonicalF32 (f32x4.demote_f64x2_zero (local.get 1)))))
)
