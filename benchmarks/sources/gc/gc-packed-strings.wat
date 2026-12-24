;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-packed-strings: the Java/Dart string. A string is an array of i16 code units, made from a passive data
;; segment by array.new_data, and joined by array.new_default and two array.copy. Each iteration makes 512
;; pairs of substrings at LCG-chosen offsets and lengths (16 to 63 units), joins each pair, and hashes the
;; joined string unit by unit (array.get_u); every string is garbage once hashed. The segment is 512 bytes of
;; ASCII, read as 256 little-endian code units.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $string (array (mut i16)))

  (data $text
    "It was the best of times, it was the worst of times, it was the age of wisdom, it was the age of "
    "foolishness, it was the epoch of belief, it was the epoch of incredulity, it was the season of Light, "
    "it was the season of Darkness, it was the spring of hope, it was the winter of despair, we had "
    "everything before us, we had nothing before us, we were all going direct to Heaven, we were all going "
    "direct the other way. In short, the period was so far like the present period, that some of its "
    "noisiest authorities")

  ;; The last string joined, live across the next iteration.
  (global $last (mut (ref null $string)) (ref.null $string))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The next state of the 32-bit LCG.
  (func $next (param $seed i32) (result i32)
    (i32.add (i32.mul (local.get $seed) (i32.const 1103515245)) (i32.const 12345)))

  ;; The substring of the text that @seed selects: an even byte offset below 384 and 16 to 63 units.
  (func $substring (param $seed i32) (result (ref $string))
    (array.new_data $string $text
      (i32.and (i32.rem_u (i32.shr_u (local.get $seed) (i32.const 8)) (i32.const 384)) (i32.const -2))
      (i32.add (i32.const 16) (i32.and (i32.shr_u (local.get $seed) (i32.const 20)) (i32.const 47)))))

  ;; @left followed by @right.
  (func $join (param $left (ref $string)) (param $right (ref $string)) (result (ref $string))
    (local $joined (ref $string))
    (local.set $joined
      (array.new_default $string (i32.add (array.len (local.get $left)) (array.len (local.get $right)))))
    (array.copy $string $string (local.get $joined) (i32.const 0)
      (local.get $left) (i32.const 0) (array.len (local.get $left)))
    (array.copy $string $string (local.get $joined) (array.len (local.get $left))
      (local.get $right) (i32.const 0) (array.len (local.get $right)))
    (local.get $joined))

  ;; The string's hash, Java's: h × 31 + unit, over every unit.
  (func $hash (param $string (ref $string)) (result i32)
    (local $index i32) (local $length i32) (local $hash i32)
    (local.set $length (array.len (local.get $string)))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $index) (local.get $length)))
        (local.set $hash (i32.add (i32.mul (local.get $hash) (i32.const 31))
                                  (array.get_u $string (local.get $string) (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $hash))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $pair i32) (local $seed i32) (local $sum i64)
    (local $joined (ref null $string))
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (global.set $last (call $substring (i32.const 0)))
    (local.set $seed (i32.const 1))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $sum (i64.const 0))
        (local.set $pair (i32.const 0))
        (loop $pairs
          (local.set $seed (call $next (local.get $seed)))
          (local.set $joined (call $join (call $substring (local.get $seed))
                                         (call $substring (call $next (local.get $seed)))))
          (local.set $seed (call $next (local.get $seed)))
          (local.set $sum
            (i64.add (local.get $sum) (i64.extend_i32_u (call $hash (ref.as_non_null (local.get $joined))))))
          (br_if $pairs (i32.ne (local.tee $pair (i32.add (local.get $pair) (i32.const 1))) (i32.const 512))))
        (global.set $last (local.get $joined))
        (local.set $checksum (call $mix (local.get $checksum) (local.get $sum)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (call $mix (local.get $checksum) (i64.extend_i32_u (call $hash (ref.as_non_null (global.get $last)))))))
