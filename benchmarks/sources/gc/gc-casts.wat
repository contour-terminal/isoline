;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-casts: br_on_cast dispatch over a depth-4 hierarchy. $shape is the root, $plane, $solid and $prism
;; extend it a level at a time, and $point is a sibling of $plane. run() fills an array with 1,024 objects of
;; all five types in an LCG's order; each iteration dispatches on every object 16 times by a chain of
;; br_on_cast, most derived type first, and reads a field of the type it lands on. The chain casts from a
;; (ref $shape) that ref.as_non_null makes, as a method's body does after its null check: WAMR's fast
;; interpreter (the pinned commit) crashes on the same chain applied to a local (ref null $shape) or
;; (ref $shape) directly.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (type $shape (sub (struct (field $id i32))))
  (type $plane (sub $shape (struct (field $id i32) (field $area i64))))
  (type $solid (sub $plane (struct (field $id i32) (field $area i64) (field $volume i64))))
  (type $prism (sub final $solid (struct (field $id i32) (field $area i64) (field $volume i64) (field $faces i32))))
  (type $point (sub final $shape (struct (field $id i32) (field $weight i32))))
  (type $shapes (array (mut (ref null $shape))))

  ;; The objects every iteration dispatches on.
  (global $objects (mut (ref null $shapes)) (ref.null $shapes))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; An object of the type @kind (0 to 4) selects, made from @value.
  (func $make (param $kind i32) (param $value i32) (result (ref $shape))
    (block $isPoint
      (block $isPrism
        (block $isSolid
          (block $isPlane
            (block $isShape
              (br_table $isShape $isPlane $isSolid $isPrism $isPoint (local.get $kind)))
            (return (struct.new $shape (local.get $value))))
          (return (struct.new $plane (local.get $value) (i64.extend_i32_u (local.get $value)))))
        (return (struct.new $solid (local.get $value) (i64.const 3) (i64.extend_i32_u (local.get $value)))))
      (return (struct.new $prism (local.get $value) (i64.const 5) (i64.const 7) (local.get $value))))
    (struct.new $point (local.get $value) (i32.const 11)))

  ;; What the dispatch on @object yields: a field of the most derived of the hierarchy's types it is.
  (func $dispatch (param $object (ref null $shape)) (result i64)
    block $isShape (result (ref $shape))
      block $isPoint (result (ref $point))
        block $isPlane (result (ref $plane))
          block $isSolid (result (ref $solid))
            block $isPrism (result (ref $prism))
              local.get $object
              ref.as_non_null
              br_on_cast $isPrism (ref $shape) (ref $prism)
              br_on_cast $isSolid (ref $shape) (ref $solid)
              br_on_cast $isPlane (ref $shape) (ref $plane)
              br_on_cast $isPoint (ref $shape) (ref $point)
              br_on_cast $isShape (ref $shape) (ref $shape)
              drop
              i64.const 0
              return
            end
            struct.get $prism $faces
            i64.extend_i32_u
            return
          end
          struct.get $solid $volume
          return
        end
        struct.get $plane $area
        return
      end
      struct.get $point $weight
      i64.extend_i32_u
      return
    end
    struct.get $shape $id
    i64.extend_i32_u)

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $objects (ref $shapes)) (local $index i32)
    (local $pass i32) (local $seed i32) (local $sum i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $objects (array.new_default $shapes (i32.const 1024)))
    (local.set $seed (i32.const 1))
    (block $filled
      (loop $fill
        (br_if $filled (i32.ge_u (local.get $index) (i32.const 1024)))
        (local.set $seed (i32.add (i32.mul (local.get $seed) (i32.const 1103515245)) (i32.const 12345)))
        (array.set $shapes (local.get $objects) (local.get $index)
          (call $make (i32.rem_u (i32.shr_u (local.get $seed) (i32.const 16)) (i32.const 5)) (local.get $index)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $fill)))
    (global.set $objects (local.get $objects))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $sum (i64.const 0))
        (local.set $pass (i32.const 0))
        (loop $passes
          (local.set $index (i32.const 0))
          (loop $objects
            (local.set $sum
              (i64.add (i64.mul (local.get $sum) (i64.const 31))
                (call $dispatch (array.get $shapes (local.get $objects) (local.get $index)))))
            (br_if $objects (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 1024))))
          (br_if $passes (i32.ne (local.tee $pass (i32.add (local.get $pass) (i32.const 1))) (i32.const 16))))
        (local.set $checksum
          (call $mix (local.get $checksum) (i64.add (local.get $sum) (i64.extend_i32_u (local.get $iteration)))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
