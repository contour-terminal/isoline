;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-fir: a 32-tap FIR filter over 4096 f32 samples, four outputs to an f32x4: each tap is a splat
;; times an unaligned v128.load of the samples, so what is timed is f32x4.mul/add, splats and unaligned
;; vector loads. Between iterations one tap changes. Every value stays finite.
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; The samples x at 0 (4096 + 32 of them), the taps h at 16640 (32), the outputs y at 16768 (4096).
  (global $x i32 (i32.const 0))
  (global $h i32 (i32.const 16640))
  (global $y i32 (i32.const 16768))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; x[n] = ((13n mod 32) - 16) / 8, h[k] = ((5k mod 16) - 8) / 16.
  (func $initialize
    (local $index i32)
    (loop $samples
      (f32.store (i32.add (global.get $x) (i32.shl (local.get $index) (i32.const 2)))
        (f32.mul (f32.convert_i32_s (i32.sub (i32.and (i32.mul (local.get $index) (i32.const 13)) (i32.const 31))
                                             (i32.const 16)))
                 (f32.const 0.125)))
      (br_if $samples (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 4128))))
    (local.set $index (i32.const 0))
    (loop $taps
      (f32.store (i32.add (global.get $h) (i32.shl (local.get $index) (i32.const 2)))
        (f32.mul (f32.convert_i32_s (i32.sub (i32.and (i32.mul (local.get $index) (i32.const 5)) (i32.const 15))
                                             (i32.const 8)))
                 (f32.const 0.0625)))
      (br_if $taps (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 32)))))

  ;; y = h * x; returns the sum of every output, lane by lane.
  (func $filter (result v128)
    (local $n i32) (local $k i32) (local $samples i32) (local $acc v128) (local $total v128)
    (loop $outputs
      (local.set $acc (v128.const i64x2 0 0))
      (local.set $samples (i32.add (global.get $x) (i32.shl (local.get $n) (i32.const 2))))
      (local.set $k (i32.const 0))
      (loop $taps
        (local.set $acc
          (f32x4.add (local.get $acc)
                     (f32x4.mul (v128.load32_splat (i32.add (global.get $h) (local.get $k)))
                                (v128.load (i32.add (local.get $samples) (local.get $k))))))
        (br_if $taps (i32.ne (local.tee $k (i32.add (local.get $k) (i32.const 4))) (i32.const 128))))
      (v128.store (i32.add (global.get $y) (i32.shl (local.get $n) (i32.const 2))) (local.get $acc))
      (local.set $total (f32x4.add (local.get $total) (local.get $acc)))
      (br_if $outputs (i32.ne (local.tee $n (i32.add (local.get $n) (i32.const 4))) (i32.const 4096))))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $total v128)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; h[iteration mod 32] = (iteration mod 16) / 16.
        (f32.store (i32.add (global.get $h) (i32.shl (i32.and (local.get $iteration) (i32.const 31)) (i32.const 2)))
          (f32.mul (f32.convert_i32_s (i32.and (local.get $iteration) (i32.const 15))) (f32.const 0.0625)))
        (local.set $total (call $filter))
        ;; The totals' bits: every value is finite, so they are the same on every engine.
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
