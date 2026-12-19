;; Relaxed SIMD: every relaxed operator on any operands, the ones whose allowed results differ among them
;; (out-of-range swizzle indices, NaN and out-of-range truncations, products whose fused and unfused sums
;; differ, mixed laneselect masks, signed zeros and NaNs to min and max, -32768 squared, -128 products), so that
;; lane 2 compares the compiled code against the reference at the choices its production rows record. Float
;; results are canonicalized lane by lane (NanPolicy::Canonicalize's rule); relaxed min and max keep their
;; signed zeros.
(module
  (func $canonicalF32 (param v128) (result v128)
    (v128.bitselect (local.get 0) (v128.const f32x4 nan nan nan nan) (f32x4.eq (local.get 0) (local.get 0))))
  (func $canonicalF64 (param v128) (result v128)
    (v128.bitselect (local.get 0) (v128.const f64x2 nan nan) (f64x2.eq (local.get 0) (local.get 0))))
  (func (export "swizzle") (param v128 v128) (result v128)
    (i8x16.relaxed_swizzle (local.get 0) (local.get 1)))
  (func (export "truncF32") (param v128) (result v128)
    (v128.xor (i32x4.relaxed_trunc_f32x4_s (local.get 0)) (i32x4.relaxed_trunc_f32x4_u (local.get 0))))
  (func (export "truncF64") (param v128) (result v128)
    (v128.xor (i32x4.relaxed_trunc_f64x2_s_zero (local.get 0)) (i32x4.relaxed_trunc_f64x2_u_zero (local.get 0))))
  (func (export "truncEdges") (param f32 f64) (result v128)
    (v128.xor
      (i32x4.relaxed_trunc_f32x4_u
        (f32x4.replace_lane 0 (f32x4.splat (local.get 0)) (f32.const 4294967296)))
      (i32x4.relaxed_trunc_f64x2_s_zero (f64x2.replace_lane 1 (f64x2.splat (local.get 1)) (f64.const -inf)))))
  (func (export "maddF32") (param v128 v128 v128) (result v128)
    (call $canonicalF32
      (f32x4.add
        (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2))
        (f32x4.relaxed_nmadd (local.get 1) (local.get 2) (local.get 0)))))
  (func (export "maddF64") (param v128 v128 v128) (result v128)
    (call $canonicalF64
      (f64x2.sub
        (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2))
        (f64x2.relaxed_nmadd (local.get 2) (local.get 0) (local.get 1)))))
  (func (export "fusedDiffers") (param f32 f64) (result v128)
    ;; x * x - x * x rounded once: a fused product keeps the low bits an unfused one drops.
    (v128.xor
      (call $canonicalF32
        (f32x4.relaxed_madd (f32x4.splat (local.get 0)) (f32x4.splat (local.get 0))
                            (f32x4.neg (f32x4.mul (f32x4.splat (local.get 0)) (f32x4.splat (local.get 0))))))
      (call $canonicalF64
        (f64x2.relaxed_nmadd (f64x2.splat (local.get 1)) (f64x2.splat (local.get 1))
                             (f64x2.mul (f64x2.splat (local.get 1)) (f64x2.splat (local.get 1)))))))
  (func (export "fusedConstant") (result v128)
    (f32x4.relaxed_madd (v128.const f32x4 1.00000012 1.5 -3 0x1.000002p+0)
                        (v128.const f32x4 1.00000012 2 7 0x1.000002p+0)
                        (v128.const f32x4 -1.00000024 0 21 -0x1.000004p+0)))
  (func (export "laneselect") (param v128 v128 v128) (result v128)
    (v128.xor
      (v128.xor (i8x16.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2))
                (i16x8.relaxed_laneselect (local.get 1) (local.get 2) (local.get 0)))
      (v128.xor (i32x4.relaxed_laneselect (local.get 2) (local.get 0) (local.get 1))
                (i64x2.relaxed_laneselect (local.get 0) (local.get 2) (local.get 1)))))
  (func (export "minMaxF32") (param v128 v128) (result v128)
    (v128.xor
      (call $canonicalF32 (f32x4.relaxed_min (local.get 0) (local.get 1)))
      (call $canonicalF32 (f32x4.relaxed_max (local.get 1) (local.get 0)))))
  (func (export "minMaxF64") (param v128 v128) (result v128)
    (v128.xor
      (call $canonicalF64 (f64x2.relaxed_min (local.get 0) (local.get 1)))
      (call $canonicalF64 (f64x2.relaxed_max (local.get 1) (local.get 0)))))
  (func (export "minMaxZeros") (param f32) (result v128)
    (v128.or
      (f32x4.relaxed_min (v128.const f32x4 0 -0 0 -0) (v128.const f32x4 -0 0 0 -0))
      (f32x4.relaxed_max (f32x4.splat (local.get 0)) (v128.const f32x4 -0 0 -0 0))))
  (func (export "q15mulr") (param v128 v128) (result v128)
    (v128.xor
      (i16x8.relaxed_q15mulr_s (local.get 0) (local.get 1))
      (i16x8.relaxed_q15mulr_s (v128.const i16x8 -32768 -32768 1 -1 0 32767 -32768 5) (local.get 0))))
  (func (export "dot") (param v128 v128 v128) (result v128)
    (v128.xor
      (i16x8.relaxed_dot_i8x16_i7x16_s (local.get 0) (local.get 1))
      (i32x4.relaxed_dot_i8x16_i7x16_add_s (local.get 1) (local.get 0) (local.get 2))))
  (func (export "dotEdges") (param v128) (result v128)
    (v128.xor
      (i16x8.relaxed_dot_i8x16_i7x16_s (v128.const i8x16 -128 -128 -128 -128 127 127 -1 0 1 2 3 4 5 6 7 8)
                                       (v128.const i8x16 -128 -128 -128 127 -128 127 -1 0 -1 -2 -3 -4 -5 -6 -7 -8))
      (i32x4.relaxed_dot_i8x16_i7x16_add_s (v128.const i8x16 -128 -128 -128 -128 -128 -128 -128 -128 1 2 3 4 5 6 7 8)
                                           (v128.const i8x16 -128 -128 -128 -128 -128 -128 -128 -128 -1 -2 -3 -4 -5 -6 -7 -8)
                                           (local.get 0))))
)
