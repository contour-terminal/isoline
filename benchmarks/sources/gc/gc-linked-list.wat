;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-linked-list: allocation and the field chase. Each iteration builds a list of 8,192 cells by prepending,
;; each holding an LCG value, then walks it four times: three walks sum the values (struct.get of the value
;; and of the next field per cell), one rewrites every value in place (struct.set). The list is garbage once
;; the iteration ends; one list from the previous iteration stays live in a global, so that a collection has
;; something to copy.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $cell (struct (field $value (mut i64)) (field $next (ref null $cell))))

  ;; The previous iteration's list, live across the next one.
  (global $previous (mut (ref null $cell)) (ref.null $cell))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; A list of @length cells, valued by an LCG seeded with @seed.
  (func $build (param $length i32) (param $seed i64) (result (ref null $cell))
    (local $list (ref null $cell))
    (block $done
      (loop $prepend
        (br_if $done (i32.eqz (local.get $length)))
        (local.set $seed (i64.add (i64.mul (local.get $seed) (i64.const 6364136223846793005))
                                  (i64.const 1442695040888963407)))
        (local.set $list (struct.new $cell (i64.shr_u (local.get $seed) (i64.const 33)) (local.get $list)))
        (local.set $length (i32.sub (local.get $length) (i32.const 1)))
        (br $prepend)))
    (local.get $list))

  ;; The sum of the list's values.
  (func $sum (param $list (ref null $cell)) (result i64)
    (local $total i64)
    (block $done
      (loop $walk
        (br_if $done (ref.is_null (local.get $list)))
        (local.set $total (i64.add (local.get $total) (struct.get $cell $value (local.get $list))))
        (local.set $list (struct.get $cell $next (local.get $list)))
        (br $walk)))
    (local.get $total))

  ;; Rewrites every value v of the list as v × 3 + @addend.
  (func $rewrite (param $list (ref null $cell)) (param $addend i64)
    (block $done
      (loop $walk
        (br_if $done (ref.is_null (local.get $list)))
        (struct.set $cell $value (local.get $list)
          (i64.add (i64.mul (struct.get $cell $value (local.get $list)) (i64.const 3)) (local.get $addend)))
        (local.set $list (struct.get $cell $next (local.get $list)))
        (br $walk)))
  )

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $list (ref null $cell))
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (global.set $previous (call $build (i32.const 8192) (i64.const 1)))
    (local.set $checksum (call $mix (local.get $checksum) (call $sum (global.get $previous))))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $list (call $build (i32.const 8192) (i64.extend_i32_u (local.get $iteration))))
        (local.set $checksum (call $mix (local.get $checksum) (call $sum (local.get $list))))
        (call $rewrite (local.get $list) (i64.extend_i32_u (local.get $iteration)))
        (local.set $checksum (call $mix (local.get $checksum) (call $sum (local.get $list))))
        (local.set $checksum (call $mix (local.get $checksum) (call $sum (global.get $previous))))
        (global.set $previous (local.get $list))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
