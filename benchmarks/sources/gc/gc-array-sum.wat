;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-array-sum: the array.get loop. run() fills an i64 array of 65,536 elements from an LCG; each
;; iteration sums it front to back by array.get, bounded by array.len, and then sets one element by
;; array.set, so that no two iterations sum the same array.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $numbers (array (mut i64)))

  ;; The array every iteration sums.
  (global $values (mut (ref null $numbers)) (ref.null $numbers))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; An array of @length LCG values.
  (func $fill (param $length i32) (result (ref $numbers))
    (local $values (ref $numbers)) (local $index i32) (local $seed i64)
    (local.set $values (array.new_default $numbers (local.get $length)))
    (local.set $seed (i64.const 7))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $index) (local.get $length)))
        (local.set $seed (i64.add (i64.mul (local.get $seed) (i64.const 6364136223846793005))
                                  (i64.const 1442695040888963407)))
        (array.set $numbers (local.get $values) (local.get $index) (i64.shr_u (local.get $seed) (i64.const 16)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $values))

  ;; The sum of the array's elements.
  (func $sum (param $values (ref $numbers)) (result i64)
    (local $index i32) (local $length i32) (local $total i64)
    (local.set $length (array.len (local.get $values)))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $index) (local.get $length)))
        (local.set $total (i64.add (local.get $total) (array.get $numbers (local.get $values) (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $total))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $values (ref $numbers)) (local $total i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $values (call $fill (i32.const 65536)))
    (global.set $values (local.get $values))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $total (call $sum (local.get $values)))
        (local.set $checksum (call $mix (local.get $checksum) (local.get $total)))
        (array.set $numbers (local.get $values)
          (i32.and (i32.mul (local.get $iteration) (i32.const 40503)) (i32.const 65535))
          (local.get $total))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
