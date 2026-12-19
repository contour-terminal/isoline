;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-popcount: the population count of a 32 KiB bitmap, sixteen bytes a step: i8x16.popcnt, widened and
;; summed by the pairwise extending adds; and which bytes hold more than four set bits, by i8x16.gt_u and
;; i8x16.bitmask, folded into a hash. x86-64 has i8x16.popcnt as one instruction only with AVX-512 BITALG
;; (vpopcntb: P5b D28). Each iteration flips the bits of one chunk.
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The bitmap at 0: xorshift32 from a fixed seed.
  (func $initialize
    (local $state i32) (local $offset i32)
    (local.set $state (i32.const 0x1b873593))
    (loop $words
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 13))))
      (local.set $state (i32.xor (local.get $state) (i32.shr_u (local.get $state) (i32.const 17))))
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 5))))
      (i32.store (local.get $offset) (local.get $state))
      (br_if $words (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 4))) (i32.const 32768)))))

  ;; The bitmap's population count, in the high half, and the hash of its dense-byte masks.
  (func $count (result i64)
    (local $offset i32) (local $counts v128) (local $sums v128) (local $hash i32)
    (loop $chunks
      (local.set $counts (i8x16.popcnt (v128.load (local.get $offset))))
      ;; At most 16 a chunk in each i16 lane, 2048 chunks: no lane passes 32768.
      (local.set $sums (i16x8.add (local.get $sums) (i16x8.extadd_pairwise_i8x16_u (local.get $counts))))
      (local.set $hash
        (i32.add (i32.mul (local.get $hash) (i32.const 31))
                 (i8x16.bitmask (i8x16.gt_u (local.get $counts) (v128.const i8x16 4 4 4 4 4 4 4 4 4 4 4 4 4 4 4 4)))))
      (br_if $chunks (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 16))) (i32.const 32768))))
    (local.set $sums (i32x4.extadd_pairwise_i16x8_u (local.get $sums)))
    (i64.or
      (i64.shl
        (i64.extend_i32_u
          (i32.add (i32.add (i32x4.extract_lane 0 (local.get $sums)) (i32x4.extract_lane 1 (local.get $sums)))
                   (i32.add (i32x4.extract_lane 2 (local.get $sums)) (i32x4.extract_lane 3 (local.get $sums)))))
        (i64.const 32))
      (i64.extend_i32_u (local.get $hash))))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $address i32)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $checksum (call $mix (local.get $checksum) (call $count)))
        ;; chunk[iteration × 7 mod 2048] ^= the iteration's low byte, splatted.
        (local.set $address (i32.shl (i32.and (i32.mul (local.get $iteration) (i32.const 7)) (i32.const 2047))
                                     (i32.const 4)))
        (v128.store (local.get $address)
          (v128.xor (v128.load (local.get $address)) (i8x16.splat (local.get $iteration))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
