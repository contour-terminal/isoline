;; SPDX-License-Identifier: Apache-2.0
;;
;; eh-no-throw: the normal path of code under handlers. A hot loop calls a function that can throw but never
;; does, inside two nested try_table blocks (a catch of the tag and a catch_all_ref), and that function
;; itself runs a cleanup handler around a further call: what is timed is what a handler costs where nothing
;; is thrown, which P5b's table-driven unwinding (D15) makes nothing.
;;
;; build-guests: features = reference-types,exceptions
(module
  (tag $overflow (param i64))

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The state a step throws above: the largest, so that none ever does. A mutable global, so that no
  ;; compiler can know that.
  (global $ceiling (mut i64) (i64.const -1))

  ;; A step of a 64-bit LCG that throws $overflow where the state passes $ceiling.
  (func $step (param $state i64) (result i64)
    (local.set $state (i64.add (i64.mul (local.get $state) (i64.const 6364136223846793005))
                               (i64.const 1442695040888963407)))
    (if (i64.gt_u (local.get $state) (global.get $ceiling))
      (then (throw $overflow (local.get $state))))
    (local.get $state))

  ;; Two steps under a cleanup handler, which throws on what it catches.
  (func $guardedStep (param $state i64) (result i64)
    (throw_ref
      (block $cleanup (result exnref)
        (return
          (try_table (result i64) (catch_all_ref $cleanup)
            (call $step (call $step (local.get $state))))))))

  ;; One iteration: 20'000 guarded steps from @state; returns the state reached.
  (func $round (param $state i64) (result i64)
    (local $index i32)
    (loop $steps
      (local.set $state
        (block $caught (result i64)
          (drop
            (block $any (result exnref)
              (br $caught
                (try_table (result i64) (catch $overflow $caught) (catch_all_ref $any)
                  (call $guardedStep (local.get $state))))))
          (unreachable)))
      (br_if $steps (i32.ne (local.tee $index (i32.add (local.get $index) (i32.const 1))) (i32.const 20000))))
    (local.get $state))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $state i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (local.set $state (i64.const 0x853c49e6748fea9b))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $state (call $round (local.get $state)))
        (local.set $checksum (call $mix (local.get $checksum) (local.get $state)))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
