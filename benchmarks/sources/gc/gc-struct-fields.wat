;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-struct-fields: struct.get and struct.set over every storage type. A $record has a mutable field of each:
;; i8, i16 (both packed: read by struct.get_s and struct.get_u), i32, i64, f32, f64 and a struct reference.
;; run() makes 256 records, each referring to the next; each iteration updates every field of every record
;; 64 times from its own fields and its successor's.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $record (struct
    (field $tiny (mut i8)) (field $small (mut i16)) (field $word (mut i32)) (field $wide (mut i64))
    (field $single (mut f32)) (field $double (mut f64)) (field $link (mut (ref null $record)))))
  (type $records (array (mut (ref null $record))))

  (global $all (mut (ref null $records)) (ref.null $records))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; One update of @record from its fields and its link's.
  (func $update (param $record (ref $record)) (param $round i32)
    (local $link (ref $record))
    (local.set $link (ref.as_non_null (struct.get $record $link (local.get $record))))
    (struct.set $record $tiny (local.get $record)
      (i32.add (struct.get_s $record $tiny (local.get $link)) (local.get $round)))
    (struct.set $record $small (local.get $record)
      (i32.xor (struct.get_u $record $small (local.get $record)) (struct.get_u $record $tiny (local.get $link))))
    (struct.set $record $word (local.get $record)
      (i32.add (struct.get $record $word (local.get $record)) (struct.get_s $record $small (local.get $link))))
    (struct.set $record $wide (local.get $record)
      (i64.add (struct.get $record $wide (local.get $link))
               (i64.extend_i32_s (struct.get $record $word (local.get $record)))))
    (struct.set $record $single (local.get $record)
      (f32.mul (struct.get $record $single (local.get $link)) (f32.const 0.5)))
    (struct.set $record $double (local.get $record)
      (f64.add (struct.get $record $double (local.get $record))
               (f64.promote_f32 (struct.get $record $single (local.get $record))))))

  ;; A fold of every record's fields.
  (func $fold (param $records (ref $records)) (result i64)
    (local $index i32) (local $sum i64) (local $record (ref $record))
    (loop $next
      (local.set $record (ref.as_non_null (array.get $records (local.get $records) (local.get $index))))
      (local.set $sum (i64.add (i64.mul (local.get $sum) (i64.const 31))
        (i64.add
          (i64.add (i64.extend_i32_u (struct.get_u $record $tiny (local.get $record)))
                   (i64.extend_i32_s (struct.get_s $record $small (local.get $record))))
          (i64.add (struct.get $record $wide (local.get $record))
                   (i64.trunc_sat_f64_s (struct.get $record $double (local.get $record)))))))
      (br_if $next (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 256))))
    (local.get $sum))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $records (ref $records)) (local $index i32)
    (local $round i32)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $records (array.new_default $records (i32.const 256)))
    (loop $make
      (array.set $records (local.get $records) (local.get $index)
        (struct.new $record (local.get $index) (i32.mul (local.get $index) (i32.const 257))
          (local.get $index) (i64.extend_i32_u (local.get $index)) (f32.convert_i32_u (local.get $index))
          (f64.const 0) (ref.null $record)))
      (br_if $make (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 256))))
    (local.set $index (i32.const 0))
    (loop $link
      (struct.set $record $link (ref.as_non_null (array.get $records (local.get $records) (local.get $index)))
        (array.get $records (local.get $records) (i32.and (i32.add (local.get $index) (i32.const 1)) (i32.const 255))))
      (br_if $link (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 256))))
    (global.set $all (local.get $records))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $round (i32.const 0))
        (loop $rounds
          (local.set $index (i32.const 0))
          (loop $each
            (call $update (ref.as_non_null (array.get $records (local.get $records) (local.get $index)))
                          (i32.add (local.get $round) (local.get $iteration)))
            (br_if $each (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 256))))
          (br_if $rounds (i32.ne (local.tee $round (i32.add (local.get $round) (i32.const 1))) (i32.const 64))))
        (local.set $checksum (call $mix (local.get $checksum) (call $fold (local.get $records))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
