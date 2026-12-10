;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-relaxed-madd: a degree-5 polynomial by Horner's rule over 4096 f32 and 2048 f64 points, each step a
;; relaxed fused multiply-add (f32x4 and f64x2 relaxed_madd, alternating with relaxed_nmadd). Every point
;; and coefficient is a small integer, so that every product and sum is exact and a fused and an unfused
;; lowering give the same result: the checksum does not depend on the choice the relaxed instructions
;; leave the engine. The coefficients change every iteration.
;;
;; build-guests: features = simd,relaxed-simd
(module
  (memory 2)

  ;; The f32 points at 0 (4096), the f64 points at 16384 (2048).
  (global $points32 i32 (i32.const 0))
  (global $points64 i32 (i32.const 16384))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; Point n is 7n mod 4, as f32 and as f64.
  (func $initialize
    (local $index i32)
    (loop $points
      (f32.store (i32.add (global.get $points32) (i32.shl (local.get $index) (i32.const 2)))
        (f32.convert_i32_s (i32.and (i32.mul (local.get $index) (i32.const 7)) (i32.const 3))))
      (br_if $points (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 4096))))
    (local.set $index (i32.const 0))
    (loop $points
      (f64.store (i32.add (global.get $points64) (i32.shl (local.get $index) (i32.const 3)))
        (f64.convert_i32_s (i32.and (i32.mul (local.get $index) (i32.const 7)) (i32.const 3))))
      (br_if $points (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 2048)))))

  ;; Coefficient k of iteration i: (i + 3k) mod 7 - 3.
  (func $coefficient (param $iteration i32) (param $k i32) (result i32)
    (i32.sub (i32.rem_u (i32.add (local.get $iteration) (i32.mul (local.get $k) (i32.const 3))) (i32.const 7))
             (i32.const 3)))

  ;; The sum of the f32 polynomial over every point, lane by lane, as i32x4.
  (func $evaluate32 (param $iteration i32) (result v128)
    (local $offset i32) (local $x v128) (local $acc v128) (local $total v128)
    (local $c0 v128) (local $c1 v128) (local $c2 v128) (local $c3 v128) (local $c4 v128) (local $c5 v128)
    (local.set $c0 (f32x4.splat (f32.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 0)))))
    (local.set $c1 (f32x4.splat (f32.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 1)))))
    (local.set $c2 (f32x4.splat (f32.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 2)))))
    (local.set $c3 (f32x4.splat (f32.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 3)))))
    (local.set $c4 (f32x4.splat (f32.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 4)))))
    (local.set $c5 (f32x4.splat (f32.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 5)))))
    (loop $points
      (local.set $x (v128.load (i32.add (global.get $points32) (local.get $offset))))
      (local.set $acc (f32x4.relaxed_madd (local.get $c5) (local.get $x) (local.get $c4)))
      (local.set $acc (f32x4.relaxed_nmadd (local.get $acc) (local.get $x) (local.get $c3)))
      (local.set $acc (f32x4.relaxed_madd (local.get $acc) (local.get $x) (local.get $c2)))
      (local.set $acc (f32x4.relaxed_nmadd (local.get $acc) (local.get $x) (local.get $c1)))
      (local.set $acc (f32x4.relaxed_madd (local.get $acc) (local.get $x) (local.get $c0)))
      (local.set $total (i32x4.add (local.get $total) (i32x4.trunc_sat_f32x4_s (local.get $acc))))
      (br_if $points (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 16))) (i32.const 16384))))
    (local.get $total))

  ;; The sum of the f64 polynomial over every point, lane by lane, as f64x2.
  (func $evaluate64 (param $iteration i32) (result v128)
    (local $offset i32) (local $x v128) (local $acc v128) (local $total v128)
    (local $c0 v128) (local $c1 v128) (local $c2 v128) (local $c3 v128) (local $c4 v128) (local $c5 v128)
    (local.set $c0 (f64x2.splat (f64.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 5)))))
    (local.set $c1 (f64x2.splat (f64.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 4)))))
    (local.set $c2 (f64x2.splat (f64.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 3)))))
    (local.set $c3 (f64x2.splat (f64.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 2)))))
    (local.set $c4 (f64x2.splat (f64.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 1)))))
    (local.set $c5 (f64x2.splat (f64.convert_i32_s (call $coefficient (local.get $iteration) (i32.const 0)))))
    (loop $points
      (local.set $x (v128.load (i32.add (global.get $points64) (local.get $offset))))
      (local.set $acc (f64x2.relaxed_madd (local.get $c5) (local.get $x) (local.get $c4)))
      (local.set $acc (f64x2.relaxed_madd (local.get $acc) (local.get $x) (local.get $c3)))
      (local.set $acc (f64x2.relaxed_nmadd (local.get $acc) (local.get $x) (local.get $c2)))
      (local.set $acc (f64x2.relaxed_madd (local.get $acc) (local.get $x) (local.get $c1)))
      (local.set $acc (f64x2.relaxed_nmadd (local.get $acc) (local.get $x) (local.get $c0)))
      (local.set $total (f64x2.add (local.get $total) (local.get $acc)))
      (br_if $points (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 16))) (i32.const 16384))))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $total v128)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $total (call $evaluate32 (local.get $iteration)))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        ;; The f64 totals are exact integers: their bits are the same on every engine.
        (local.set $total (call $evaluate64 (local.get $iteration)))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
