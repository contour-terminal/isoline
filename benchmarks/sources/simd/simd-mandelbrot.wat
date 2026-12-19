;; SPDX-License-Identifier: Apache-2.0
;;
;; simd-mandelbrot: the escape time of a 64 × 48 grid, four pixels to an f32x4, at most 64 steps a pixel. A
;; lane that has escaped keeps its value (v128.bitselect under the f32x4.le mask), and its step count stops
;; (i32x4.sub of the mask); a vector leaves its loop when v128.any_true says every lane has escaped. Each
;; iteration shifts the view, so that every iteration computes another picture.
;;
;; build-guests: features = simd
(module
  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The total of the grid's step counts for the view whose left edge is @left.
  (func $picture (param $left f32) (result i64)
    (local $row i32) (local $column i32) (local $step i32)
    (local $cr v128) (local $ci v128) (local $zr v128) (local $zi v128)
    (local $zr2 v128) (local $zi2 v128) (local $active v128) (local $counts v128) (local $total v128)
    (loop $rows
      (local.set $ci (f32x4.splat (f32.add (f32.const -1.2)
                                           (f32.mul (f32.convert_i32_s (local.get $row)) (f32.const 0.05)))))
      (local.set $column (i32.const 0))
      (loop $columns
        ;; The four pixels' real parts: left + (column + lane) × 3/64.
        (local.set $cr
          (f32x4.add
            (f32x4.splat (f32.add (local.get $left)
                                  (f32.mul (f32.convert_i32_s (local.get $column)) (f32.const 0.046875))))
            (v128.const f32x4 0 0.046875 0.09375 0.140625)))
        (local.set $zr (v128.const i64x2 0 0))
        (local.set $zi (v128.const i64x2 0 0))
        (local.set $counts (v128.const i64x2 0 0))
        (local.set $step (i32.const 0))
        (block $escaped
          (loop $steps
            (local.set $zr2 (f32x4.mul (local.get $zr) (local.get $zr)))
            (local.set $zi2 (f32x4.mul (local.get $zi) (local.get $zi)))
            (local.set $active (f32x4.le (f32x4.add (local.get $zr2) (local.get $zi2)) (v128.const f32x4 4 4 4 4)))
            (br_if $escaped (i32.eqz (v128.any_true (local.get $active))))
            (local.set $counts (i32x4.sub (local.get $counts) (local.get $active)))
            (local.set $zi
              (v128.bitselect
                (f32x4.add (f32x4.mul (f32x4.add (local.get $zr) (local.get $zr)) (local.get $zi)) (local.get $ci))
                (local.get $zi)
                (local.get $active)))
            (local.set $zr
              (v128.bitselect
                (f32x4.add (f32x4.sub (local.get $zr2) (local.get $zi2)) (local.get $cr))
                (local.get $zr)
                (local.get $active)))
            (br_if $steps (i32.ne (local.tee $step (i32.add (local.get $step) (i32.const 1))) (i32.const 64)))))
        (local.set $total (i32x4.add (local.get $total) (local.get $counts)))
        (br_if $columns (i32.ne (local.tee $column (i32.add (local.get $column) (i32.const 4))) (i32.const 64))))
      (br_if $rows (i32.ne (local.tee $row (i32.add (local.get $row) (i32.const 1))) (i32.const 48))))
    ;; The four lanes' totals, as one 64-bit value each pair.
    (i64.add (i64x2.extract_lane 0 (local.get $total)) (i64x2.extract_lane 1 (local.get $total))))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; The left edge moves right by 1/64 per iteration, and back every eighth.
        (local.set $checksum
          (call $mix (local.get $checksum)
            (call $picture
              (f32.add (f32.const -2.25)
                       (f32.mul (f32.convert_i32_s (i32.and (local.get $iteration) (i32.const 7)))
                                (f32.const 0.015625))))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
