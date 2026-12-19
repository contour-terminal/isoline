;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-transpose-shuffle: a 64 × 64 i32 matrix transposed in 4 × 4 blocks by i8x16.shuffle (the unpack
;; pairs of 32-bit and 64-bit lanes), each row of the result then permuted by i8x16.swizzle with an index
;; vector that rotates by a byte each iteration. The two matrices swap roles every iteration.
;;
;; build-guests: features = simd
(module
  (memory 1)

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The matrix at 0: element (i, j) = (64i + j) × 2654435761.
  (func $initialize
    (local $index i32)
    (loop $elements
      (i32.store (i32.shl (local.get $index) (i32.const 2)) (i32.mul (local.get $index) (i32.const 2654435761)))
      (br_if $elements (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 4096)))))

  ;; Transposes the matrix at @source into @target, swizzling each row it writes by @indices; returns the
  ;; xor of every row written.
  (func $transpose (param $source i32) (param $target i32) (param $indices v128) (result v128)
    (local $blockRow i32) (local $blockColumn i32) (local $in i32) (local $out i32)
    (local $r0 v128) (local $r1 v128) (local $r2 v128) (local $r3 v128)
    (local $t0 v128) (local $t1 v128) (local $t2 v128) (local $t3 v128)
    (local $o v128) (local $total v128)
    (loop $blockRows
      (local.set $blockColumn (i32.const 0))
      (loop $blockColumns
        ;; Rows 4·blockRow … +3 of the source, columns 4·blockColumn … +3.
        (local.set $in (i32.add (local.get $source)
                                (i32.add (i32.shl (local.get $blockRow) (i32.const 10))
                                         (i32.shl (local.get $blockColumn) (i32.const 4)))))
        (local.set $r0 (v128.load offset=0 (local.get $in)))
        (local.set $r1 (v128.load offset=256 (local.get $in)))
        (local.set $r2 (v128.load offset=512 (local.get $in)))
        (local.set $r3 (v128.load offset=768 (local.get $in)))
        ;; a0 b0 a1 b1, a2 b2 a3 b3 (and c, d alike).
        (local.set $t0 (i8x16.shuffle 0 1 2 3 16 17 18 19 4 5 6 7 20 21 22 23 (local.get $r0) (local.get $r1)))
        (local.set $t1 (i8x16.shuffle 8 9 10 11 24 25 26 27 12 13 14 15 28 29 30 31 (local.get $r0) (local.get $r1)))
        (local.set $t2 (i8x16.shuffle 0 1 2 3 16 17 18 19 4 5 6 7 20 21 22 23 (local.get $r2) (local.get $r3)))
        (local.set $t3 (i8x16.shuffle 8 9 10 11 24 25 26 27 12 13 14 15 28 29 30 31 (local.get $r2) (local.get $r3)))
        ;; Rows 4·blockColumn … +3 of the target, columns 4·blockRow … +3.
        (local.set $out (i32.add (local.get $target)
                                 (i32.add (i32.shl (local.get $blockColumn) (i32.const 10))
                                          (i32.shl (local.get $blockRow) (i32.const 4)))))
        (local.set $o (i8x16.swizzle
                        (i8x16.shuffle 0 1 2 3 4 5 6 7 16 17 18 19 20 21 22 23 (local.get $t0) (local.get $t2))
                        (local.get $indices)))
        (v128.store offset=0 (local.get $out) (local.get $o))
        (local.set $total (v128.xor (local.get $total) (local.get $o)))
        (local.set $o (i8x16.swizzle
                        (i8x16.shuffle 8 9 10 11 12 13 14 15 24 25 26 27 28 29 30 31 (local.get $t0) (local.get $t2))
                        (local.get $indices)))
        (v128.store offset=256 (local.get $out) (local.get $o))
        (local.set $total (v128.xor (local.get $total) (local.get $o)))
        (local.set $o (i8x16.swizzle
                        (i8x16.shuffle 0 1 2 3 4 5 6 7 16 17 18 19 20 21 22 23 (local.get $t1) (local.get $t3))
                        (local.get $indices)))
        (v128.store offset=512 (local.get $out) (local.get $o))
        (local.set $total (v128.xor (local.get $total) (local.get $o)))
        (local.set $o (i8x16.swizzle
                        (i8x16.shuffle 8 9 10 11 12 13 14 15 24 25 26 27 28 29 30 31 (local.get $t1) (local.get $t3))
                        (local.get $indices)))
        (v128.store offset=768 (local.get $out) (local.get $o))
        (local.set $total (v128.xor (local.get $total) (local.get $o)))
        (br_if $blockColumns
          (i32.ne (local.tee $blockColumn (i32.add (local.get $blockColumn) (i32.const 1))) (i32.const 16))))
      (br_if $blockRows (i32.ne (local.tee $blockRow (i32.add (local.get $blockRow) (i32.const 1))) (i32.const 16))))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $source i32) (local $target i32) (local $swap i32)
    (local $indices v128) (local $total v128)
    (call $initialize)
    (local.set $target (i32.const 16384))
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; The byte indices 0 … 15 rotated by the iteration: lane l takes byte (l + iteration) mod 16, except
        ;; lanes 7 and 15, which keep (l + iteration) mod 32, so that half the time they name no byte and are
        ;; zero.
        (local.set $indices
          (v128.and
            (i8x16.add (v128.const i8x16 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15) (i8x16.splat (local.get $iteration)))
            (v128.const i8x16 15 15 15 15 15 15 15 31 15 15 15 15 15 15 15 31)))
        (local.set $total (call $transpose (local.get $source) (local.get $target) (local.get $indices)))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 0 (local.get $total))))
        (local.set $checksum (call $mix (local.get $checksum) (i64x2.extract_lane 1 (local.get $total))))
        (local.set $swap (local.get $source))
        (local.set $source (local.get $target))
        (local.set $target (local.get $swap))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
