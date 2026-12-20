;; SPDX-License-Identifier: Apache-2.0
;;
;; gc-vtable-dispatch: the Kotlin/Java method call. An $object holds its class's $vtable and a mutable state;
;; a vtable holds two methods as typed function references. A call loads the object's vtable (struct.get),
;; the method from it (struct.get), and calls it with the object as its receiver (call_ref). run() makes 1,024
;; objects of four classes in an LCG's order; each iteration calls a method on every object 32 times,
;; alternating the two slots.
;;
;; build-guests: features = reference-types,function-references,gc
(module
  (rec
    (type $object (struct (field $vtable (ref $vtable)) (field $state (mut i64))))
    (type $vtable (struct (field $step (ref $method)) (field $value (ref $method))))
    (type $method (func (param (ref $object) i64) (result i64))))
  (type $objects (array (mut (ref null $object))))

  (elem declare func $stepAdd $stepMultiply $stepRotate $stepMix $valueState $valueHalf $valueMask $valueSum)

  ;; Each class's vtable.
  (global $adder (ref $vtable) (struct.new $vtable (ref.func $stepAdd) (ref.func $valueState)))
  (global $multiplier (ref $vtable) (struct.new $vtable (ref.func $stepMultiply) (ref.func $valueHalf)))
  (global $rotator (ref $vtable) (struct.new $vtable (ref.func $stepRotate) (ref.func $valueMask)))
  (global $mixer (ref $vtable) (struct.new $vtable (ref.func $stepMix) (ref.func $valueSum)))

  (global $all (mut (ref null $objects)) (ref.null $objects))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The step methods: each changes the receiver's state by its argument and returns the new state.
  (func $stepAdd (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (struct.set $object $state (local.get $self) (i64.add (struct.get $object $state (local.get $self)) (local.get $x)))
    (struct.get $object $state (local.get $self)))
  (func $stepMultiply (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (struct.set $object $state (local.get $self)
      (i64.mul (struct.get $object $state (local.get $self)) (i64.or (local.get $x) (i64.const 1))))
    (struct.get $object $state (local.get $self)))
  (func $stepRotate (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (struct.set $object $state (local.get $self)
      (i64.rotl (struct.get $object $state (local.get $self)) (local.get $x)))
    (struct.get $object $state (local.get $self)))
  (func $stepMix (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (struct.set $object $state (local.get $self)
      (call $mix (struct.get $object $state (local.get $self)) (local.get $x)))
    (struct.get $object $state (local.get $self)))

  ;; The value methods: each reads the receiver's state and leaves it.
  (func $valueState (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (struct.get $object $state (local.get $self)))
  (func $valueHalf (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (i64.shr_u (struct.get $object $state (local.get $self)) (i64.const 1)))
  (func $valueMask (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (i64.and (struct.get $object $state (local.get $self)) (local.get $x)))
  (func $valueSum (type $method) (param $self (ref $object)) (param $x i64) (result i64)
    (i64.add (struct.get $object $state (local.get $self)) (local.get $x)))

  ;; The class @kind (0 to 3) selects.
  (func $classOf (param $kind i32) (result (ref $vtable))
    (block $isMixer
      (block $isRotator
        (block $isMultiplier
          (block $isAdder
            (br_table $isAdder $isMultiplier $isRotator $isMixer (local.get $kind)))
          (return (global.get $adder)))
        (return (global.get $multiplier)))
      (return (global.get $rotator)))
    (global.get $mixer))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $objects (ref $objects)) (local $index i32)
    (local $seed i32) (local $pass i32) (local $object (ref $object)) (local $acc i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $objects (array.new_default $objects (i32.const 1024)))
    (local.set $seed (i32.const 1))
    (loop $make
      (local.set $seed (i32.add (i32.mul (local.get $seed) (i32.const 1103515245)) (i32.const 12345)))
      (array.set $objects (local.get $objects) (local.get $index)
        (struct.new $object (call $classOf (i32.and (i32.shr_u (local.get $seed) (i32.const 16)) (i32.const 3)))
                            (i64.extend_i32_u (local.get $index))))
      (br_if $make (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 1024))))
    (global.set $all (local.get $objects))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $acc (i64.extend_i32_u (local.get $iteration)))
        (local.set $pass (i32.const 0))
        (loop $passes
          (local.set $index (i32.const 0))
          (loop $each
            (local.set $object (ref.as_non_null (array.get $objects (local.get $objects) (local.get $index))))
            (if (i32.and (local.get $pass) (i32.const 1))
              (then
                (local.set $acc
                  (call_ref $method (local.get $object) (local.get $acc)
                    (struct.get $vtable $value (struct.get $object $vtable (local.get $object))))))
              (else
                (local.set $acc
                  (call_ref $method (local.get $object) (i64.and (local.get $acc) (i64.const 63))
                    (struct.get $vtable $step (struct.get $object $vtable (local.get $object)))))))
            (br_if $each (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 1024))))
          (br_if $passes (i32.ne (local.tee $pass (i32.add (local.get $pass) (i32.const 1))) (i32.const 32))))
        (local.set $checksum (call $mix (local.get $checksum) (local.get $acc)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
