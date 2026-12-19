;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-memchr: every occurrence of a byte in 64 KiB of pseudo-random bytes, sixteen bytes a step:
;; i8x16.eq against the splatted needle, v128.any_true to pass over a chunk without one, and i8x16.bitmask
;; with i32.ctz to walk the matches of a chunk that has some. Each iteration looks for another byte.
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The haystack: xorshift32 from a fixed seed, its low byte each step.
  (func $initialize
    (local $state i32) (local $offset i32)
    (local.set $state (i32.const 0x9e3779b9))
    (loop $bytes
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 13))))
      (local.set $state (i32.xor (local.get $state) (i32.shr_u (local.get $state) (i32.const 17))))
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 5))))
      (i32.store8 (local.get $offset) (local.get $state))
      (br_if $bytes (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 1))) (i32.const 65536)))))

  ;; The count of @needle's occurrences in the haystack, in the high half, and the sum of their offsets.
  (func $search (param $needle i32) (result i64)
    (local $offset i32) (local $splat v128) (local $bits i32) (local $count i64) (local $positions i64)
    (local.set $splat (i8x16.splat (local.get $needle)))
    (loop $chunks
      (local.set $bits (i8x16.bitmask (i8x16.eq (v128.load (local.get $offset)) (local.get $splat))))
      (block $none
        (br_if $none (i32.eqz (local.get $bits)))
        (loop $matches
          (local.set $count (i64.add (local.get $count) (i64.const 1)))
          (local.set $positions
            (i64.add (local.get $positions)
                     (i64.extend_i32_u (i32.add (local.get $offset) (i32.ctz (local.get $bits))))))
          (br_if $matches
            (local.tee $bits (i32.and (local.get $bits) (i32.sub (local.get $bits) (i32.const 1)))))))
      (br_if $chunks (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 16))) (i32.const 65536))))
    (i64.or (i64.shl (local.get $count) (i64.const 32)) (local.get $positions)))

  ;; The count of chunks holding @needle at all, by v128.any_true.
  (func $chunksHolding (param $needle i32) (result i64)
    (local $offset i32) (local $splat v128) (local $count i64)
    (local.set $splat (i8x16.splat (local.get $needle)))
    (loop $chunks
      (if (v128.any_true (i8x16.eq (v128.load (local.get $offset)) (local.get $splat)))
        (then (local.set $count (i64.add (local.get $count) (i64.const 1)))))
      (br_if $chunks (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 16))) (i32.const 65536))))
    (local.get $count))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $needle i32)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $needle (i32.and (i32.mul (local.get $iteration) (i32.const 37)) (i32.const 255)))
        (local.set $checksum (call $mix (local.get $checksum) (call $search (local.get $needle))))
        (local.set $checksum (call $mix (local.get $checksum) (call $chunksHolding (local.get $needle))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
