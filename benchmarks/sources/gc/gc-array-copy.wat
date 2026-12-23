;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-array-copy: array.copy and array.fill. run() makes two i64 arrays and two arrays of struct references,
;; 8,192 elements each, the reference arrays filled with 64 distinct boxes. Each iteration makes 256
;; copies, LCG-chosen in source, destination and length (up to 2,048 elements), alternating the direction and
;; the element kind, overlapping copies within one array among them, and one array.fill per 16 copies; then
;; folds a sample of the elements into the checksum.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $box (struct (field $value i64)))
  (type $numbers (array (mut i64)))
  (type $boxes (array (mut (ref null $box))))

  (global $leftNumbers (mut (ref null $numbers)) (ref.null $numbers))
  (global $rightNumbers (mut (ref null $numbers)) (ref.null $numbers))
  (global $leftBoxes (mut (ref null $boxes)) (ref.null $boxes))
  (global $rightBoxes (mut (ref null $boxes)) (ref.null $boxes))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The next state of the 32-bit LCG.
  (func $next (param $seed i32) (result i32)
    (i32.add (i32.mul (local.get $seed) (i32.const 1103515245)) (i32.const 12345)))

  ;; The sum of every 64th element of the four arrays (a box's value for a reference, 0 for null).
  (func $sample (result i64)
    (local $index i32) (local $sum i64) (local $box (ref null $box))
    (loop $next
      (local.set $sum (i64.add (local.get $sum)
        (i64.add (array.get $numbers (global.get $leftNumbers) (local.get $index))
                 (array.get $numbers (global.get $rightNumbers) (local.get $index)))))
      (local.set $box (array.get $boxes (global.get $leftBoxes) (local.get $index)))
      (if (i32.eqz (ref.is_null (local.get $box)))
        (then (local.set $sum (i64.add (local.get $sum) (struct.get $box $value (local.get $box))))))
      (local.set $box (array.get $boxes (global.get $rightBoxes) (local.get $index)))
      (if (i32.eqz (ref.is_null (local.get $box)))
        (then (local.set $sum (i64.xor (local.get $sum) (struct.get $box $value (local.get $box))))))
      (br_if $next (i32.lt_u (local.tee $index (i32.add (local.get $index) (i32.const 64))) (i32.const 8192))))
    (local.get $sum))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $index i32) (local $copy i32) (local $seed i32)
    (local $source i32) (local $destination i32) (local $length i32)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (global.set $leftNumbers (array.new_default $numbers (i32.const 8192)))
    (global.set $rightNumbers (array.new $numbers (i64.const 3) (i32.const 8192)))
    (global.set $leftBoxes (array.new_default $boxes (i32.const 8192)))
    (global.set $rightBoxes (array.new_default $boxes (i32.const 8192)))
    (loop $fill
      (array.set $numbers (global.get $leftNumbers) (local.get $index) (i64.extend_i32_u (local.get $index)))
      (array.set $boxes (global.get $leftBoxes) (local.get $index)
        (struct.new $box (i64.extend_i32_u (i32.and (local.get $index) (i32.const 63)))))
      (br_if $fill (i32.lt_u (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 8192))))
    (local.set $seed (i32.const 1))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $copy (i32.const 0))
        (loop $copies
          (local.set $seed (call $next (local.get $seed)))
          (local.set $length (i32.and (i32.shr_u (local.get $seed) (i32.const 8)) (i32.const 2047)))
          (local.set $seed (call $next (local.get $seed)))
          (local.set $source (i32.rem_u (i32.shr_u (local.get $seed) (i32.const 8))
                                        (i32.sub (i32.const 8193) (local.get $length))))
          (local.set $seed (call $next (local.get $seed)))
          (local.set $destination (i32.rem_u (i32.shr_u (local.get $seed) (i32.const 8))
                                             (i32.sub (i32.const 8193) (local.get $length))))
          (block $copied
            (block $boxesWithin
              (block $boxesAcross
                (block $numbersWithin
                  (block $numbersAcross
                    (br_table $numbersAcross $numbersWithin $boxesAcross $boxesWithin
                      (i32.and (local.get $copy) (i32.const 3))))
                  (array.copy $numbers $numbers
                    (global.get $rightNumbers) (local.get $destination)
                    (global.get $leftNumbers) (local.get $source) (local.get $length))
                  (br $copied))
                (array.copy $numbers $numbers
                  (global.get $leftNumbers) (local.get $destination)
                  (global.get $leftNumbers) (local.get $source) (local.get $length))
                (br $copied))
              (array.copy $boxes $boxes
                (global.get $rightBoxes) (local.get $destination)
                (global.get $leftBoxes) (local.get $source) (local.get $length))
              (br $copied))
            (array.copy $boxes $boxes
              (global.get $leftBoxes) (local.get $destination)
              (global.get $rightBoxes) (local.get $source) (local.get $length)))
          (if (i32.eqz (i32.and (local.get $copy) (i32.const 15)))
            (then
              (array.fill $numbers (global.get $rightNumbers) (local.get $source)
                (i64.extend_i32_u (local.get $iteration)) (i32.shr_u (local.get $length) (i32.const 2)))))
          (br_if $copies (i32.ne (local.tee $copy (i32.add (local.get $copy) (i32.const 1))) (i32.const 256))))
        (local.set $checksum (call $mix (local.get $checksum) (call $sample)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.set $checksum (call $mix (local.get $checksum) (call $sample)))
    (local.get $checksum)))
