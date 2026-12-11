;; A call's exnref result that nothing reads, left on the operand stack across a later safepoint: a throw, a
;; throw_ref, or a call that throws. The reference's root set holds it all the same, so the compiled code
;; stores it into its root cell from the call's fixed result register (the ModuleGenerator's finding when
;; exception handling was first offered to the compiled engine, P5b Task 17). Both a null and a caught
;; exception are carried dead; the sweeps of a store holding them see the same roots on every engine.
(module
  (type $pair (func (result i32 exnref)))
  (tag $e (param i32))
  (table 2 funcref)
  (elem (i32.const 0) $null $held)
  (func $null (type $pair) (i32.const 7) (ref.null exn))
  (func $held (type $pair)
    (block $h (result i32 exnref)
      (try_table (catch_ref $e $h) (throw $e (i32.const 5)))
      (unreachable)))
  (func $thrower (param i32) (throw $e (local.get 0)))
  ;; The dead pair across a throw the caller's try_table catches.
  (func (export "acrossThrow") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h)
        (call_indirect (type $pair) (i32.and (local.get 0) (i32.const 1)))
        (throw $e (i32.add (local.get 0) (i32.const 100))))
      (i32.const -1)))
  ;; The dead pair across a call that throws.
  (func (export "acrossCall") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h)
        (call_indirect (type $pair) (i32.and (local.get 0) (i32.const 1)))
        (call $thrower (i32.add (local.get 0) (i32.const 200)))
        (unreachable))
      (i32.const -1)))
  ;; The dead pair across a throw_ref of the exception the second call caught, or of a null (a trap).
  (func (export "acrossThrowRef") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h)
        (call_indirect (type $pair) (i32.and (local.get 0) (i32.const 1)))
        (call_indirect (type $pair) (i32.and (local.get 0) (i32.const 1)))
        (throw_ref))
      (i32.const -1)))
)
