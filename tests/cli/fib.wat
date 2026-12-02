;; SPDX-License-Identifier: Apache-2.0
;;
;; The guest of the `isoline run` end-to-end tests (tests/CMakeLists.txt) and of the README's example: no
;; imports, so that `run` takes it; a function of arguments and a trap.
(module
  ;; The n-th Fibonacci number, iteratively: fib(0) = 0, fib(1) = 1.
  (func (export "fib") (param $n i32) (result i64)
    (local $a i64)
    (local $b i64)
    (local $next i64)
    (local.set $b (i64.const 1))
    (block $done
      (loop $step
        (br_if $done (i32.eqz (local.get $n)))
        (local.set $next (i64.add (local.get $a) (local.get $b)))
        (local.set $a (local.get $b))
        (local.set $b (local.get $next))
        (local.set $n (i32.sub (local.get $n) (i32.const 1)))
        (br $step)))
    (local.get $a))
  (func (export "crash") unreachable))
