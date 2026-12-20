;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-i31: boxing arithmetic, the shape of a dynamic language's small integers. An array of 4,096 anyref
;; slots holds i31 boxes; each iteration takes 32,768 steps, each casting two slots back to i31ref
;; (ref.cast), unboxing them (i31.get_s and i31.get_u), combining them, and boxing the result into a slot
;; (ref.i31). No step allocates.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $slots (array (mut anyref)))

  ;; The boxes every iteration works on.
  (global $boxes (mut (ref null $slots)) (ref.null $slots))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The signed value of the box in slot @index.
  (func $signed (param $boxes (ref $slots)) (param $index i32) (result i32)
    (i31.get_s (ref.cast (ref i31) (array.get $slots (local.get $boxes) (local.get $index)))))

  ;; The unsigned value of the box in slot @index.
  (func $unsigned (param $boxes (ref $slots)) (param $index i32) (result i32)
    (i31.get_u (ref.cast (ref i31) (array.get $slots (local.get $boxes) (local.get $index)))))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $boxes (ref $slots)) (local $index i32)
    (local $step i32) (local $a i32) (local $b i32) (local $sum i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $boxes (array.new_default $slots (i32.const 4096)))
    (block $filled
      (loop $fill
        (br_if $filled (i32.ge_u (local.get $index) (i32.const 4096)))
        (array.set $slots (local.get $boxes) (local.get $index)
          (ref.i31 (i32.sub (i32.mul (local.get $index) (i32.const 2654435761)) (i32.const 1000))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $fill)))
    (global.set $boxes (local.get $boxes))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $sum (i64.const 0))
        (local.set $step (i32.const 0))
        (loop $steps
          (local.set $index (i32.and (i32.mul (local.get $step) (i32.const 40503)) (i32.const 4095)))
          (local.set $a (call $signed (local.get $boxes) (local.get $index)))
          (local.set $b (call $unsigned (local.get $boxes) (i32.and (i32.add (local.get $index) (i32.const 1))
                                                                     (i32.const 4095))))
          (local.set $sum (i64.add (local.get $sum) (i64.extend_i32_s (local.get $a))))
          (array.set $slots (local.get $boxes) (local.get $index)
            (ref.i31 (i32.add (i32.xor (local.get $a) (i32.shr_u (local.get $b) (i32.const 3)))
                              (local.get $iteration))))
          (br_if $steps (i32.ne (local.tee $step (i32.add (local.get $step) (i32.const 1))) (i32.const 32768))))
        (local.set $checksum (call $mix (local.get $checksum) (local.get $sum)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
