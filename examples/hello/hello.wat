;; SPDX-License-Identifier: Apache-2.0
;;
;; The guest of the hello example: a WebAssembly module in its text format, which the host compiles to
;; a binary at run time (examples/hello/main.cpp), so that no binary is kept in the repository.

(module
  ;; The host's logger: prints the len bytes of this module's memory at ptr.
  (import "env" "log" (func $log (param $ptr i32) (param $len i32)))

  (memory (export "memory") 1)

  ;; The greeting, 23 bytes at address 16.
  (data (i32.const 16) "Hello from WebAssembly!")

  ;; Greets through the host's logger.
  (func (export "greet")
    (call $log (i32.const 16) (i32.const 23)))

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
    (local.get $a)))
