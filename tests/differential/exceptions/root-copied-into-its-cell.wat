;; A call's exnref result that lives across a throw the function catches, read only after it: the allocator
;; places it in its root cell from the call's fixed result register on, so the copy out of that register is
;; the root's store (P5b Decision D16). The compiled code once stored it a second time in the same gap, two
;; moves into one place, and the compiler aborted (ParallelMoves' precondition): the ModuleGenerator's finding
;; in Differential.guardOutOfBoundsAgrees (entropy 551) once exception handling was compiled (P5b-b). Both a
;; null and a caught exception are carried across the throw and kept in a global, which the sweeps see.
(module
  (type $pair (func (result i32 exnref)))
  (tag $e (param i32))
  (table 2 funcref)
  (elem (i32.const 0) $null $held)
  (global $kept (mut exnref) (ref.null exn))
  (func $null (type $pair) (i32.const 7) (ref.null exn))
  (func $held (type $pair)
    (block $h (result i32 exnref)
      (try_table (catch_ref $e $h) (throw $e (i32.const 5)))
      (unreachable)))
  (func (export "acrossThrow") (param i32) (result i32)
    (call_indirect (type $pair) (i32.and (local.get 0) (i32.const 1)))
    (block $h (result exnref)
      (try_table (catch_all_ref $h) (throw $e (local.get 0)))
      (unreachable))
    (drop)
    (global.set $kept))
)
