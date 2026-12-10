;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-matmul-f32: C = A × B over 64 × 64 f32 matrices, register-blocked: each step keeps four f32x4
;; accumulators (16 columns of a row of C) live across the k loop, so what is timed is f32x4.mul/add,
;; splat and v128 loads, and the register allocation of v128 values. Between iterations one element of A
;; changes, so that every iteration computes another product. No value reaches 2^24, so every sum is exact
;; and no NaN or infinity arises.
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; A at 0, B at 16384, C at 32768: row-major, 256 bytes a row.
  (global $a i32 (i32.const 0))
  (global $b i32 (i32.const 16384))
  (global $c i32 (i32.const 32768))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; A[i][k] = (3i + 5k) mod 8, B[k][j] = (7k + 11j) mod 8 - 3.
  (func $initialize
    (local $row i32) (local $column i32) (local $offset i32)
    (loop $rows
      (local.set $column (i32.const 0))
      (loop $columns
        (local.set $offset (i32.shl (i32.add (i32.shl (local.get $row) (i32.const 6)) (local.get $column))
                                    (i32.const 2)))
        (f32.store (i32.add (global.get $a) (local.get $offset))
          (f32.convert_i32_s
            (i32.and (i32.add (i32.mul (local.get $row) (i32.const 3)) (i32.mul (local.get $column) (i32.const 5)))
                     (i32.const 7))))
        (f32.store (i32.add (global.get $b) (local.get $offset))
          (f32.convert_i32_s
            (i32.sub
              (i32.and (i32.add (i32.mul (local.get $row) (i32.const 7)) (i32.mul (local.get $column) (i32.const 11)))
                       (i32.const 7))
              (i32.const 3))))
        (br_if $columns (i32.ne (local.tee $column (i32.add (local.get $column) (i32.const 1))) (i32.const 64))))
      (br_if $rows (i32.ne (local.tee $row (i32.add (local.get $row) (i32.const 1))) (i32.const 64)))))

  ;; C = A × B.
  (func $multiply
    (local $row i32) (local $block i32) (local $k i32)
    (local $rowA i32) (local $rowB i32) (local $out i32)
    (local $splat v128) (local $acc0 v128) (local $acc1 v128) (local $acc2 v128) (local $acc3 v128)
    (loop $rows
      (local.set $rowA (i32.add (global.get $a) (i32.shl (local.get $row) (i32.const 8))))
      (local.set $block (i32.const 0))
      (loop $blocks
        (local.set $acc0 (v128.const i64x2 0 0))
        (local.set $acc1 (v128.const i64x2 0 0))
        (local.set $acc2 (v128.const i64x2 0 0))
        (local.set $acc3 (v128.const i64x2 0 0))
        (local.set $k (i32.const 0))
        (loop $inner
          (local.set $splat (v128.load32_splat (i32.add (local.get $rowA) (i32.shl (local.get $k) (i32.const 2)))))
          (local.set $rowB (i32.add (i32.add (global.get $b) (i32.shl (local.get $k) (i32.const 8)))
                                    (local.get $block)))
          (local.set $acc0 (f32x4.add (local.get $acc0)
                                      (f32x4.mul (local.get $splat) (v128.load offset=0 (local.get $rowB)))))
          (local.set $acc1 (f32x4.add (local.get $acc1)
                                      (f32x4.mul (local.get $splat) (v128.load offset=16 (local.get $rowB)))))
          (local.set $acc2 (f32x4.add (local.get $acc2)
                                      (f32x4.mul (local.get $splat) (v128.load offset=32 (local.get $rowB)))))
          (local.set $acc3 (f32x4.add (local.get $acc3)
                                      (f32x4.mul (local.get $splat) (v128.load offset=48 (local.get $rowB)))))
          (br_if $inner (i32.ne (local.tee $k (i32.add (local.get $k) (i32.const 1))) (i32.const 64))))
        (local.set $out (i32.add (i32.add (global.get $c) (i32.shl (local.get $row) (i32.const 8)))
                                 (local.get $block)))
        (v128.store offset=0 (local.get $out) (local.get $acc0))
        (v128.store offset=16 (local.get $out) (local.get $acc1))
        (v128.store offset=32 (local.get $out) (local.get $acc2))
        (v128.store offset=48 (local.get $out) (local.get $acc3))
        (br_if $blocks (i32.ne (local.tee $block (i32.add (local.get $block) (i32.const 64))) (i32.const 256))))
      (br_if $rows (i32.ne (local.tee $row (i32.add (local.get $row) (i32.const 1))) (i32.const 64)))))

  ;; The checksum of C's diagonal, its elements truncated to integers.
  (func $diagonal (param $checksum i64) (result i64)
    (local $index i32)
    (loop $elements
      (local.set $checksum
        (call $mix (local.get $checksum)
          (i64.trunc_sat_f32_s
            (f32.load (i32.add (global.get $c) (i32.mul (local.get $index) (i32.const 260)))))))
      (br_if $elements (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 64))))
    (local.get $checksum))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64)
    (call $initialize)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; A[iteration mod 64][(iteration / 64) mod 64] = iteration mod 8.
        (f32.store
          (i32.add (global.get $a)
                   (i32.shl (i32.add (i32.shl (i32.and (local.get $iteration) (i32.const 63)) (i32.const 6))
                                     (i32.and (i32.shr_u (local.get $iteration) (i32.const 6)) (i32.const 63)))
                            (i32.const 2)))
          (f32.convert_i32_s (i32.and (local.get $iteration) (i32.const 7))))
        (call $multiply)
        (local.set $checksum (call $diagonal (local.get $checksum)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
