;; Integer SIMD: lane-wise arithmetic, saturating and averaging, shifts by a variable count, comparisons, the
;; reductions to a scalar, and the widening, narrowing and pairwise operations, of every integer shape.
(module
  (func (export "i8x16Arith") (param v128 v128) (result v128)
    (i8x16.add_sat_u
      (i8x16.sub_sat_s (i8x16.add (local.get 0) (local.get 1)) (i8x16.sub (local.get 1) (local.get 0)))
      (i8x16.avgr_u (i8x16.abs (local.get 0)) (i8x16.neg (local.get 1)))))
  (func (export "i8x16MinMax") (param v128 v128) (result v128)
    (v128.xor
      (i8x16.min_s (local.get 0) (local.get 1))
      (i8x16.max_u (i8x16.popcnt (local.get 0)) (i8x16.min_u (local.get 1) (local.get 0)))))
  (func (export "i16x8Arith") (param v128 v128) (result v128)
    (i16x8.add_sat_s
      (i16x8.mul (local.get 0) (local.get 1))
      (i16x8.q15mulr_sat_s (i16x8.sub_sat_u (local.get 0) (local.get 1)) (i16x8.avgr_u (local.get 1) (local.get 0)))))
  (func (export "i32x4Arith") (param v128 v128) (result v128)
    (i32x4.add
      (i32x4.mul (local.get 0) (i32x4.max_s (local.get 1) (local.get 0)))
      (i32x4.dot_i16x8_s (local.get 0) (i32x4.min_u (local.get 1) (i32x4.abs (local.get 0))))))
  (func (export "i64x2Arith") (param v128 v128) (result v128)
    (i64x2.sub (i64x2.mul (local.get 0) (local.get 1)) (i64x2.abs (i64x2.neg (local.get 1)))))
  (func (export "shifts") (param v128 i32) (result v128)
    (v128.or
      (v128.or (i8x16.shl (local.get 0) (local.get 1)) (i16x8.shr_s (local.get 0) (local.get 1)))
      (v128.xor (i32x4.shr_u (local.get 0) (local.get 1)) (i64x2.shr_s (local.get 0) (local.get 1)))))
  (func (export "constantShifts") (param v128) (result v128)
    (v128.or
      (v128.andnot (i8x16.shr_u (local.get 0) (i32.const 9)) (i16x8.shl (local.get 0) (i32.const 15)))
      (v128.xor (i32x4.shr_s (local.get 0) (i32.const 31)) (i64x2.shl (local.get 0) (i32.const 64)))))
  (func (export "compare") (param v128 v128) (result v128)
    (v128.bitselect
      (i8x16.lt_s (local.get 0) (local.get 1))
      (i16x8.ge_u (local.get 0) (local.get 1))
      (v128.or (i32x4.ne (local.get 0) (local.get 1)) (i64x2.le_s (local.get 1) (local.get 0)))))
  (func (export "reduce") (param v128 v128) (result i32)
    (i32.add
      (i32.add (i8x16.bitmask (local.get 0)) (i32.shl (i16x8.bitmask (local.get 1)) (i32.const 16)))
      (i32.add
        (i32.add (i32x4.bitmask (local.get 0)) (i64x2.bitmask (local.get 1)))
        (i32.add
          (i32.add (v128.any_true (local.get 0)) (i8x16.all_true (local.get 1)))
          (i32.add (i16x8.all_true (local.get 0)) (i32.add (i32x4.all_true (local.get 1))
                                                           (i64x2.all_true (local.get 0))))))))
  (func (export "widen") (param v128 v128) (result v128)
    (i64x2.add
      (i64x2.extmul_low_i32x4_s (local.get 0) (local.get 1))
      (i64x2.extend_high_i32x4_u
        (i32x4.add (i32x4.extadd_pairwise_i16x8_s (local.get 0))
                   (i32x4.extmul_high_i16x8_u (local.get 1) (local.get 0))))))
  (func (export "narrow") (param v128 v128) (result v128)
    (i8x16.narrow_i16x8_u
      (i16x8.narrow_i32x4_s (local.get 0) (local.get 1))
      (i16x8.add (i16x8.extend_low_i8x16_s (local.get 1)) (i16x8.extadd_pairwise_i8x16_u (local.get 0)))))
)
