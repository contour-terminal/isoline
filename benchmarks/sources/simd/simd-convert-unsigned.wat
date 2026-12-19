;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-convert-unsigned: unsigned conversions over 4096 u32 values that span the whole range, in place:
;; f32x4.convert_i32x4_u and back by i32x4.trunc_sat_f32x4_u after an offset that drives some lanes negative
;; (they saturate to 0), and f64x2.convert_low_i32x4_u and back by i32x4.trunc_sat_f64x2_u_zero after a
;; scale that drives some past 2^32 (they saturate to 0xffffffff). x86-64 has the f32 pair as one
;; instruction each only with AVX-512 (vcvtudq2ps, vcvttps2udq: P5b D28). No value is a NaN.
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; Value n at 4n: n × 0x9e3779b9, which spans the u32 range.
  (func $initialize
    (local $index i32)
    (loop $values
      (i32.store (i32.shl (local.get $index) (i32.const 2)) (i32.mul (local.get $index) (i32.const 0x9e3779b9)))
      (br_if $values (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 4096)))))

  ;; One pass with the f32 offset @offset and the f64 scale @scale; returns the xor of every new value.
  (func $pass (param $offset f32) (param $scale f64) (result v128)
    (local $address i32) (local $value v128) (local $single v128) (local $double v128) (local $total v128)
    (loop $vectors
      (local.set $value (v128.load (local.get $address)))
      ;; Through f32: four lanes, some below zero after the offset.
      (local.set $single
        (i32x4.trunc_sat_f32x4_u
          (f32x4.sub (f32x4.convert_i32x4_u (local.get $value)) (f32x4.splat (local.get $offset)))))
      ;; Through f64: the low two lanes, then the high two moved down; some past 2^32 after the scale.
      (local.set $double
        (i32x4.trunc_sat_f64x2_u_zero
          (f64x2.mul (f64x2.convert_low_i32x4_u (local.get $value)) (f64x2.splat (local.get $scale)))))
      (local.set $double
        (i8x16.shuffle 0 1 2 3 4 5 6 7 16 17 18 19 20 21 22 23
          (local.get $double)
          (i32x4.trunc_sat_f64x2_u_zero
            (f64x2.mul (f64x2.convert_low_i32x4_u
                         (i8x16.shuffle 8 9 10 11 12 13 14 15 8 9 10 11 12 13 14 15
                           (local.get $value) (local.get $value)))
                       (f64x2.splat (local.get $scale))))))
      (local.set $value (i32x4.add (local.get $single) (v128.xor (local.get $double) (local.get $value))))
      (v128.store (local.get $address) (local.get $value))
      (local.set $total (v128.xor (local.get $total) (local.get $value)))
      (br_if $vectors (i32.ne (local.tee $address (i32.add (local.get $address) (i32.const 16))) (i32.const 16384))))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $total v128)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; The offset: (iteration mod 256) × 2^24; the scale: 0.5 … 1.5 in steps of 1/16.
        (local.set $total
          (call $pass
            (f32.mul (f32.convert_i32_u (i32.and (local.get $iteration) (i32.const 255))) (f32.const 16777216))
            (f64.add (f64.const 0.5)
                     (f64.mul (f64.convert_i32_u (i32.and (local.get $iteration) (i32.const 15))) (f64.const 0.0625)))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
