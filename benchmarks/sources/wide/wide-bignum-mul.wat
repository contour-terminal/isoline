;; SPDX-License-Identifier: Apache-2.0
;;
;; wide-bignum-mul: schoolbook multiplication of two 2048-bit numbers (32 limbs of 64 bits), each partial
;; product by i64.mul_wide_u and each carry chain by i64.add128, the instructions the wide-arithmetic
;; proposal adds for this. Each iteration multiplies, then takes the product's low half as the next first
;; factor and its high half, made odd, as the next second one; both factors stay odd, so neither is ever 0.
;;
;; build-guests: features = wide-arithmetic
(module
  (memory 1)

  ;; The factors a at 0 and b at 256 (32 limbs each, least significant first), the product p at 512 (64).
  (global $a i32 (i32.const 0))
  (global $b i32 (i32.const 256))
  (global $p i32 (i32.const 512))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The factors: xorshift64 limbs from a fixed seed, the lowest limb of each made odd.
  (func $initialize
    (local $state i64) (local $offset i32)
    (local.set $state (i64.const 0x6a09e667f3bcc909))
    (loop $limbs
      (local.set $state (i64.xor (local.get $state) (i64.shl (local.get $state) (i64.const 13))))
      (local.set $state (i64.xor (local.get $state) (i64.shr_u (local.get $state) (i64.const 7))))
      (local.set $state (i64.xor (local.get $state) (i64.shl (local.get $state) (i64.const 17))))
      (i64.store (local.get $offset) (local.get $state))
      (br_if $limbs (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 8))) (i32.const 512))))
    (i64.store (global.get $a) (i64.or (i64.load (global.get $a)) (i64.const 1)))
    (i64.store (global.get $b) (i64.or (i64.load (global.get $b)) (i64.const 1))))

  ;; p = a × b.
  (func $multiply
    (local $i i32) (local $j i32) (local $factor i64) (local $carry i64) (local $low i64) (local $high i64)
    (local $slot i32)
    (memory.fill (global.get $p) (i32.const 0) (i32.const 512))
    (loop $rows
      (local.set $factor (i64.load (i32.add (global.get $a) (local.get $i))))
      (local.set $carry (i64.const 0))
      (local.set $j (i32.const 0))
      (loop $columns
        (local.set $slot (i32.add (global.get $p) (i32.add (local.get $i) (local.get $j))))
        ;; (high, low) = factor × b[j] + p[i + j] + carry: at most (2^64 - 1)^2 + 2 (2^64 - 1) < 2^128.
        (i64.mul_wide_u (local.get $factor) (i64.load (i32.add (global.get $b) (local.get $j))))
        (local.set $high)
        (local.set $low)
        (i64.add128 (local.get $low) (local.get $high) (i64.load (local.get $slot)) (i64.const 0))
        (local.set $high)
        (local.set $low)
        (i64.add128 (local.get $low) (local.get $high) (local.get $carry) (i64.const 0))
        (local.set $carry)
        (local.set $low)
        (i64.store (local.get $slot) (local.get $low))
        (br_if $columns (i32.ne (local.tee $j (i32.add (local.get $j) (i32.const 8))) (i32.const 256))))
      (i64.store (i32.add (global.get $p) (i32.add (local.get $i) (i32.const 256))) (local.get $carry))
      (br_if $rows (i32.ne (local.tee $i (i32.add (local.get $i) (i32.const 8))) (i32.const 256)))))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (call $multiply)
        (local.set $checksum (call $mix (local.get $checksum) (i64.load (global.get $p))))
        (local.set $checksum (call $mix (local.get $checksum) (i64.load offset=248 (global.get $p))))
        (local.set $checksum (call $mix (local.get $checksum) (i64.load offset=504 (global.get $p))))
        ;; a = p mod 2^2048 (odd, as both factors are); b = (p >> 2048) | 1.
        (memory.copy (global.get $a) (global.get $p) (i32.const 256))
        (memory.copy (global.get $b) (i32.add (global.get $p) (i32.const 256)) (i32.const 256))
        (i64.store (global.get $b) (i64.or (i64.load (global.get $b)) (i64.const 1)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
