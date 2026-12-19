;; SPDX-License-Identifier: Apache-2.0
;;
;; tailcall-threaded-interpreter: a bytecode interpreter in the threaded style tail calls make possible:
;; each handler does its operation and then dispatches the next one with return_call_indirect through a
;; table of handlers, so that the interpreter runs in one native frame however long its program runs. The
;; program is a loop of seven operations run 1000 times, ten times an iteration, from seeds that change.
;;
;; build-guests: features = tail-call
(module
  (memory 1)

  ;; A handler: the program counter of its operation, the accumulator and the loop counter; it returns the
  ;; accumulator when the program halts.
  (type $handler (func (param $pc i32) (param $acc i64) (param $counter i32) (result i64)))

  (table $handlers 8 funcref)
  (elem (table $handlers) (i32.const 0) func $halt $add $multiply $xorShift $addCounter $loop $rotate $setCounter)

  ;; One FNV-1a step of the checksum: the shim's benchmark_mix().
  (func $mix (param $checksum i64) (param $value i64) (result i64)
    (i64.mul (i64.xor (local.get $checksum) (local.get $value)) (i64.const 0x100000001b3)))

  ;; The operation at @pc, its opcode a byte and its operand the byte after it.
  (func $operand (param $pc i32) (result i32)
    (i32.load8_u offset=1 (local.get $pc)))

  ;; 0: halt, returning the accumulator.
  (func $halt (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (local.get $acc))

  ;; 1: acc += operand.
  (func $add (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (return_call_indirect $handlers (type $handler)
      (i32.add (local.get $pc) (i32.const 2))
      (i64.add (local.get $acc) (i64.extend_i32_u (call $operand (local.get $pc))))
      (local.get $counter)
      (i32.load8_u offset=2 (local.get $pc))))

  ;; 2: acc ×= operand.
  (func $multiply (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (return_call_indirect $handlers (type $handler)
      (i32.add (local.get $pc) (i32.const 2))
      (i64.mul (local.get $acc) (i64.extend_i32_u (call $operand (local.get $pc))))
      (local.get $counter)
      (i32.load8_u offset=2 (local.get $pc))))

  ;; 3: acc ^= acc >> operand.
  (func $xorShift (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (return_call_indirect $handlers (type $handler)
      (i32.add (local.get $pc) (i32.const 2))
      (i64.xor (local.get $acc) (i64.shr_u (local.get $acc) (i64.extend_i32_u (call $operand (local.get $pc)))))
      (local.get $counter)
      (i32.load8_u offset=2 (local.get $pc))))

  ;; 4: acc += counter.
  (func $addCounter (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (return_call_indirect $handlers (type $handler)
      (i32.add (local.get $pc) (i32.const 2))
      (i64.add (local.get $acc) (i64.extend_i32_u (local.get $counter)))
      (local.get $counter)
      (i32.load8_u offset=2 (local.get $pc))))

  ;; 5: counter -= 1; jump to operand unless it reached zero.
  (func $loop (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (local $next i32)
    (local.set $counter (i32.sub (local.get $counter) (i32.const 1)))
    (local.set $next
      (select (call $operand (local.get $pc)) (i32.add (local.get $pc) (i32.const 2)) (local.get $counter)))
    (return_call_indirect $handlers (type $handler)
      (local.get $next)
      (local.get $acc)
      (local.get $counter)
      (i32.load8_u (local.get $next))))

  ;; 6: acc = rotl(acc, operand).
  (func $rotate (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (return_call_indirect $handlers (type $handler)
      (i32.add (local.get $pc) (i32.const 2))
      (i64.rotl (local.get $acc) (i64.extend_i32_u (call $operand (local.get $pc))))
      (local.get $counter)
      (i32.load8_u offset=2 (local.get $pc))))

  ;; 7: counter = operand × 8.
  (func $setCounter (type $handler) (param $pc i32) (param $acc i64) (param $counter i32) (result i64)
    (return_call_indirect $handlers (type $handler)
      (i32.add (local.get $pc) (i32.const 2))
      (local.get $acc)
      (i32.shl (call $operand (local.get $pc)) (i32.const 3))
      (i32.load8_u offset=2 (local.get $pc))))

  ;; The program at 0: counter = 1000; loop { acc += 7; acc ×= 31; acc ^= acc >> 13; acc += counter;
  ;; acc = rotl(acc, 5); acc ×= 3 } while --counter; halt.
  (data (i32.const 0)
    "\07\7d"            ;;  0: setCounter 125 (× 8 = 1000)
    "\01\07"            ;;  2: add 7
    "\02\1f"            ;;  4: multiply 31
    "\03\0d"            ;;  6: xorShift 13
    "\04\00"            ;;  8: addCounter
    "\06\05"            ;; 10: rotate 5
    "\02\03"            ;; 12: multiply 3
    "\05\02"            ;; 14: loop to 2
    "\00\00")           ;; 16: halt

  (func (export "run") (param $iterations i32) (result i64)
    (local $iteration i32) (local $checksum i64) (local $program i32)
    (local.set $checksum (i64.const 0xcbf29ce484222325))
    (block $done
      (loop $iterate
        (br_if $done (i32.ge_s (local.get $iteration) (local.get $iterations)))
        ;; Ten runs of the program an iteration, each from its own seed.
        (local.set $program (i32.const 0))
        (loop $programs
          (local.set $checksum
            (call $mix (local.get $checksum)
              (call_indirect $handlers (type $handler)
                (i32.const 0)
                (i64.extend_i32_u (i32.add (i32.mul (local.get $iteration) (i32.const 10)) (local.get $program)))
                (i32.const 0)
                (i32.load8_u (i32.const 0)))))
          (br_if $programs (i32.ne (local.tee $program (i32.add (local.get $program) (i32.const 1))) (i32.const 10))))
        (local.set $iteration (i32.add (local.get $iteration) (i32.const 1)))
        (br $iterate)))
    (local.get $checksum)))
