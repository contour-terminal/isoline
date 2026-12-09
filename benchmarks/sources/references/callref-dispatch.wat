;; SPDX-License-Identifier: Apache-2.0
;;
;; callref-dispatch: dynamic dispatch through typed function references. A table of (ref null $binary)
;; holds eight operations; each step takes one out by table.get, checks it with br_on_null, and calls it
;; with call_ref, which needs no signature check, unlike call_indirect. Every 16th step goes through a
;; reference held in a mutable global instead, made non-null by ref.as_non_null. 50'000 steps an iteration.
;;
;; build-guests: features = reference-types,function-references
(module
  (type $binary (func (param i64 i64) (result i64)))

  (table $operations 8 (ref null $binary))
  (elem (table $operations) (i32.const 0) (ref null $binary)
    (ref.func $add) (ref.func $subtract) (ref.func $multiply) (ref.func $xor)
    (ref.func $rotate) (ref.func $minimum) (ref.func $mixHalves) (ref.func $average))

  ;; The operation the global steps call; reassigned every iteration.
  (global $chosen (mut (ref null $binary)) (ref.func $add))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  (func $add (type $binary) (param $a i64) (param $b i64) (result i64)
    (i64.add (local.get $a) (local.get $b)))
  (func $subtract (type $binary) (param $a i64) (param $b i64) (result i64)
    (i64.sub (local.get $a) (local.get $b)))
  (func $multiply (type $binary) (param $a i64) (param $b i64) (result i64)
    (i64.mul (local.get $a) (i64.or (local.get $b) (i64.const 1))))
  (func $xor (type $binary) (param $a i64) (param $b i64) (result i64)
    (i64.xor (local.get $a) (local.get $b)))
  (func $rotate (type $binary) (param $a i64) (param $b i64) (result i64)
    (i64.rotl (local.get $a) (local.get $b)))
  (func $minimum (type $binary) (param $a i64) (param $b i64) (result i64)
    (select (local.get $a) (local.get $b) (i64.lt_u (local.get $a) (local.get $b))))
  (func $mixHalves (type $binary) (param $a i64) (param $b i64) (result i64)
    (i64.add (i64.shr_u (local.get $a) (i64.const 32)) (i64.shl (local.get $b) (i64.const 32))))
  (func $average (type $binary) (param $a i64) (param $b i64) (result i64)
    (i64.add (i64.shr_u (local.get $a) (i64.const 1)) (i64.shr_u (local.get $b) (i64.const 1))))

  ;; One iteration: 50'000 steps of acc = operation(acc, x), x = x × LCG; returns acc.
  (func $round (param $acc i64) (param $x i64) (result i64)
    (local $step i32) (local $operation (ref null $binary))
    (loop $steps
      (local.set $x (i64.add (i64.mul (local.get $x) (i64.const 6364136223846793005)) (i64.const 1)))
      (if (i32.eqz (i32.and (local.get $step) (i32.const 15)))
        (then
          (local.set $acc
            (call_ref $binary (local.get $acc) (local.get $x) (ref.as_non_null (global.get $chosen)))))
        (else
          (local.set $operation
            (table.get $operations (i32.wrap_i64 (i64.shr_u (local.get $x) (i64.const 61)))))
          (local.set $acc
            (block $missing (result i64)
              (call_ref $binary (local.get $acc) (local.get $x)
                (br_on_null $missing (local.get $operation)))))))
      (br_if $steps (i32.ne (local.tee $step (i32.add (local.get $step) (i32.const 1))) (i32.const 50000))))
    (local.get $acc))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $acc i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $acc (i64.const 1))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (global.set $chosen (table.get $operations (i32.and (local.get $iteration) (i32.const 7))))
        (local.set $acc (call $round (local.get $acc) (i64.extend_i32_u (local.get $iteration))))
        (local.set $checksum (call $mix (local.get $checksum) (local.get $acc)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
