;; SPDX-License-Identifier: Apache-2.0
;;
;; tailcall-mutual: three functions that hand a count and a state to one another by return_call, 100'000
;; times an iteration, each choosing its successor by a bit of the state. Without tail calls the recursion
;; would be 100'000 frames deep; with them it runs in one frame, so what is timed is the direct tail call:
;; its argument moves and the release of the caller's frame.
;;
;; build-guests: features = tail-call
(module
  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; Each step: stop at a count of zero; otherwise change the state and pass it on, to $second or $third by
  ;; its lowest bit.
  (func $first (param $count i32) (param $state i64) (result i64)
    (if (i32.eqz (local.get $count)) (then (return (local.get $state))))
    (local.set $state (i64.add (i64.mul (local.get $state) (i64.const 3)) (i64.const 1)))
    (if (i32.wrap_i64 (i64.and (local.get $state) (i64.const 1)))
      (then (return_call $second (i32.sub (local.get $count) (i32.const 1)) (local.get $state))))
    (return_call $third (i32.sub (local.get $count) (i32.const 1)) (local.get $state)))

  ;; As $first: on to $first or $third.
  (func $second (param $count i32) (param $state i64) (result i64)
    (if (i32.eqz (local.get $count)) (then (return (local.get $state))))
    (local.set $state (i64.xor (local.get $state) (i64.shr_u (local.get $state) (i64.const 7))))
    (if (i32.wrap_i64 (i64.and (local.get $state) (i64.const 2)))
      (then (return_call $first (i32.sub (local.get $count) (i32.const 1)) (local.get $state))))
    (return_call $third (i32.sub (local.get $count) (i32.const 1)) (local.get $state)))

  ;; As $first: on to $first or $second, with an extra argument's worth of work in the state.
  (func $third (param $count i32) (param $state i64) (result i64)
    (if (i32.eqz (local.get $count)) (then (return (local.get $state))))
    (local.set $state (i64.rotl (i64.add (local.get $state) (i64.extend_i32_u (local.get $count))) (i64.const 9)))
    (if (i32.wrap_i64 (i64.and (local.get $state) (i64.const 4)))
      (then (return_call $first (i32.sub (local.get $count) (i32.const 1)) (local.get $state))))
    (return_call $second (i32.sub (local.get $count) (i32.const 1)) (local.get $state)))

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        (local.set $checksum
          (call $mix (local.get $checksum)
            (call $first (i32.const 100000) (i64.extend_i32_u (local.get $iteration)))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
