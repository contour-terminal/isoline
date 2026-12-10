;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-i8-shift: byte-lane shifts over 32 KiB, in place: i8x16.shl, i8x16.shr_s and i8x16.shr_u by constant
;; counts, and i8x16.shl and i8x16.shr_u by counts that change every iteration. x86-64 has no byte shift; with
;; GFNI each is one vgf2p8affineqb (P5b D29).
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The bytes at 0: xorshift32 from a fixed seed.
  (func $initialize
    (local $state i32) (local $offset i32)
    (local.set $state (i32.const 0x85ebca6b))
    (loop $words
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 13))))
      (local.set $state (i32.xor (local.get $state) (i32.shr_u (local.get $state) (i32.const 17))))
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 5))))
      (i32.store (local.get $offset) (local.get $state))
      (br_if $words (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 4))) (i32.const 32768)))))

  ;; One pass with the variable counts @left and @right; returns the xor of every new chunk.
  (func $pass (param $left i32) (param $right i32) (result v128)
    (local $offset i32) (local $value v128) (local $total v128)
    (loop $chunks
      (local.set $value (v128.load (local.get $offset)))
      (local.set $value
        (i8x16.add
          (v128.xor (v128.xor (i8x16.shl (local.get $value) (i32.const 3)) (i8x16.shr_s (local.get $value) (i32.const 1)))
                    (i8x16.shr_u (local.get $value) (i32.const 5)))
          (i8x16.sub (i8x16.shl (local.get $value) (local.get $left))
                     (i8x16.shr_u (local.get $value) (local.get $right)))))
      ;; A constant per chunk, so that no byte settles at a fixed point.
      (local.set $value (i8x16.add (local.get $value) (i8x16.splat (i32.add (local.get $offset) (i32.const 0x3b)))))
      (v128.store (local.get $offset) (local.get $value))
      (local.set $total (v128.xor (local.get $total) (local.get $value)))
      (br_if $chunks (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 16))) (i32.const 32768))))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $total v128)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; The left count 0 … 7, the right one 0 … 15: a byte shift takes its count modulo 8.
        (local.set $total
          (call $pass (i32.and (local.get $iteration) (i32.const 7))
                      (i32.and (i32.shr_u (local.get $iteration) (i32.const 3)) (i32.const 15))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
