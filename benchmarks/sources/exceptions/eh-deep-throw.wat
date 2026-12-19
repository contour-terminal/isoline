;; SPDX-License-Identifier: Apache-2.0
;;
;; eh-deep-throw: exceptions thrown from the bottom of a recursion 16 … 79 frames deep and caught at its top.
;; Every eighth frame is a cleanup frame: it catches whatever passes (try_table catch_all_ref), counts it,
;; and throws it on with throw_ref, as a C++ destructor's landing pad does; the frames between have no
;; handler. Half the descents throw, with an i32 payload; the other half return normally, so the normal
;; path of the same frames is timed too.
;;
;; build-guests: features = reference-types,exceptions
(module
  (tag $failure (param i32))

  ;; How many cleanup frames an exception has passed.
  (global $cleanups (mut i32) (i32.const 0))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; @depth frames down, throws $failure(@value) where @value is even, else returns @value; each frame on the
  ;; way back adds one.
  (func $descend (param $depth i32) (param $value i32) (result i32)
    (local $exception exnref)
    (if (i32.eqz (local.get $depth))
      (then
        (if (i32.eqz (i32.and (local.get $value) (i32.const 1)))
          (then (throw $failure (local.get $value))))
        (return (local.get $value))))
    (if (i32.eqz (i32.and (local.get $depth) (i32.const 7)))
      (then
        ;; A cleanup frame.
        (local.set $exception
          (block $cleanup (result exnref)
            (return
              (i32.add
                (try_table (result i32) (catch_all_ref $cleanup)
                  (call $descend (i32.sub (local.get $depth) (i32.const 1)) (local.get $value)))
                (i32.const 1)))))
        (global.set $cleanups (i32.add (global.get $cleanups) (i32.const 1)))
        (throw_ref (local.get $exception))))
    (i32.add (call $descend (i32.sub (local.get $depth) (i32.const 1)) (local.get $value)) (i32.const 1)))

  ;; One iteration: 256 descents; returns the sum of what they returned and of what they threw, times 3.
  (func $round (param $iteration i32) (result i64)
    (local $index i32) (local $value i32) (local $sum i64)
    (loop $descents
      (local.set $value (i32.add (i32.mul (local.get $iteration) (i32.const 256)) (local.get $index)))
      (local.set $sum
        (i64.add (local.get $sum)
          (block $handled (result i64)
            ;; Here with the payload, where the descent threw.
            (i64.mul (i64.const 3)
              (i64.extend_i32_u
                (block $caught (result i32)
                  (br $handled
                    (i64.extend_i32_u
                      (try_table (result i32) (catch $failure $caught)
                        (call $descend
                          (i32.add (i32.const 16)
                                   (i32.and (i32.mul (local.get $value) (i32.const 13)) (i32.const 63)))
                          (local.get $value)))))))))))
      (br_if $descents (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 256))))
    (local.get $sum))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64)
    (global.set $cleanups (i32.const 0))
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $checksum (call $mix (local.get $checksum) (call $round (local.get $iteration))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (call $mix (local.get $checksum) (i64.extend_i32_u (global.get $cleanups)))))
