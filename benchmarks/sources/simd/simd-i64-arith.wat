;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-i64-arith: 64-bit lane arithmetic over 2048 i64 values, in place: each pair is multiplied
;; (i64x2.mul), its absolute value shifted right arithmetically (i64x2.abs, i64x2.shr_s) by a count that
;; changes every iteration, and the two added. These are the operations x86-64 has a single instruction for
;; only with AVX-512 (vpmullq, vpabsq, vpsraq: P5b D28).
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The values at 0: xorshift64 from a fixed seed.
  (func $initialize
    (local $state i64) (local $offset i32)
    (local.set $state (i64.const 0x9e3779b97f4a7c15))
    (loop $values
      (local.set $state (i64.xor (local.get $state) (i64.shl (local.get $state) (i64.const 13))))
      (local.set $state (i64.xor (local.get $state) (i64.shr_u (local.get $state) (i64.const 7))))
      (local.set $state (i64.xor (local.get $state) (i64.shl (local.get $state) (i64.const 17))))
      (i64.store (local.get $offset) (local.get $state))
      (br_if $values (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 8))) (i32.const 16384)))))

  ;; One pass over the values with the shift count @shift; returns the xor of every new value.
  (func $pass (param $shift i32) (result v128)
    (local $offset i32) (local $value v128) (local $total v128)
    (loop $pairs
      (local.set $value (v128.load (local.get $offset)))
      (local.set $value
        (i64x2.add
          (i64x2.mul (local.get $value) (v128.const i64x2 0x5851f42d4c957f2d 0x14057b7ef767814f))
          (i64x2.shr_s (i64x2.abs (local.get $value)) (local.get $shift))))
      (v128.store (local.get $offset) (local.get $value))
      (local.set $total (v128.xor (local.get $total) (local.get $value)))
      (br_if $pairs (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 16))) (i32.const 16384))))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $total v128)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; Shift counts 1 … 63, and 64 (which shr_s takes modulo 64, as 0) every 64th iteration.
        (local.set $total (call $pass (i32.add (i32.and (local.get $iteration) (i32.const 63)) (i32.const 1))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
