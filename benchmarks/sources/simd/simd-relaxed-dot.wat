;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-relaxed-dot: a quantized matrix-vector product, 64 rows of 256 signed bytes against 256-byte
;; weight vectors, by i32x4.relaxed_dot_i8x16_i7x16_add_s, and a pairwise pass by
;; i16x8.relaxed_dot_i8x16_i7x16_s. Every weight is in 0 … 127 (the i7 operand), so that no intermediate
;; saturates and the result is the one the relaxed instructions leave no choice in. Each iteration takes
;; the weight vectors in another order and changes a byte of the matrix.
;;
;; build-guests: features = simd,relaxed-simd
(module
  (memory 1)

  ;; The matrix at 0 (64 rows of 256 bytes), the 8 weight vectors at 16384 (256 bytes each).
  (global $matrix i32 (i32.const 0))
  (global $weights i32 (i32.const 16384))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The matrix: xorshift32 bytes, any sign; the weights: xorshift32 bytes masked to 0 … 127.
  (func $initialize
    (local $state i32) (local $offset i32)
    (local.set $state (i32.const 0x2545f491))
    (loop $bytes
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 13))))
      (local.set $state (i32.xor (local.get $state) (i32.shr_u (local.get $state) (i32.const 17))))
      (local.set $state (i32.xor (local.get $state) (i32.shl (local.get $state) (i32.const 5))))
      (if (i32.lt_u (local.get $offset) (global.get $weights))
        (then (i32.store8 (local.get $offset) (local.get $state)))
        (else (i32.store8 (local.get $offset) (i32.and (local.get $state) (i32.const 127)))))
      (br_if $bytes (i32.ne (local.tee $offset (i32.add (local.get $offset) (i32.const 1))) (i32.const 18432)))))

  ;; Every row's dot product with its weight vector (row + @iteration mod 8), lane by lane, summed.
  (func $product (param $iteration i32) (result v128)
    (local $row i32) (local $chunk i32) (local $rowStart i32) (local $weightStart i32)
    (local $acc v128) (local $pairs v128) (local $total v128)
    (loop $rows
      (local.set $rowStart (i32.add (global.get $matrix) (i32.shl (local.get $row) (i32.const 8))))
      (local.set $weightStart
        (i32.add (global.get $weights)
                 (i32.shl (i32.and (i32.add (local.get $row) (local.get $iteration)) (i32.const 7)) (i32.const 8))))
      (local.set $acc (v128.const i64x2 0 0))
      (local.set $chunk (i32.const 0))
      (loop $chunks
        (local.set $acc
          (i32x4.relaxed_dot_i8x16_i7x16_add_s
            (v128.load (i32.add (local.get $rowStart) (local.get $chunk)))
            (v128.load (i32.add (local.get $weightStart) (local.get $chunk)))
            (local.get $acc)))
        (br_if $chunks (i32.ne (local.tee $chunk (i32.add (local.get $chunk) (i32.const 16))) (i32.const 256))))
      ;; The first chunk once more, pairwise into i16 lanes.
      (local.set $pairs
        (i16x8.relaxed_dot_i8x16_i7x16_s (v128.load (local.get $rowStart)) (v128.load (local.get $weightStart))))
      (local.set $total
        (i32x4.add (i32x4.add (local.get $total) (local.get $acc))
                   (i32x4.extadd_pairwise_i16x8_s (local.get $pairs))))
      (br_if $rows (i32.ne (local.tee $row (i32.add (local.get $row) (i32.const 1))) (i32.const 64))))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $total v128) (local $address i32)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $total (call $product (local.get $iteration)))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        ;; matrix[iteration × 97 mod 16384] ^= 0x5a.
        (local.set $address (i32.and (i32.mul (local.get $iteration) (i32.const 97)) (i32.const 16383)))
        (i32.store8 (local.get $address) (i32.xor (i32.load8_u (local.get $address)) (i32.const 0x5a)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
