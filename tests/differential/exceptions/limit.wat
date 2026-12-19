;; Exceptions held live, one by each of every k frames of a recursion, until the store's exception arena is
;; full of live ones: the throw past it traps ExceptionLimitExceeded after its sweep found every one live.
;; $thrown counts the throws begun, so the globals after the trap name the throw that tripped the limit.
(module
  (tag $value (param i32))
  (global $thrown (export "thrown") (mut i32) (i32.const 0))
  (func $hold (param $depth i32) (param $every i32) (result i32) (local $held exnref)
    (global.set $thrown (i32.add (global.get $thrown) (i32.const 1)))
    (local.set $held
      (block $caught (result exnref)
        (try_table (catch_all_ref $caught) (throw $value (local.get $depth)))
        (unreachable)))
    (if (i32.rem_u (local.get $depth) (local.get $every)) (then (local.set $held (ref.null exn))))
    (if (i32.eqz (local.get $depth)) (then (return (i32.const 0))))
    (i32.add (call $hold (i32.sub (local.get $depth) (i32.const 1)) (local.get $every)) (i32.const 1)))
  (func (export "holdEvery1") (result i32) (call $hold (i32.const 900) (i32.const 1)))
  (func (export "holdEvery3") (result i32) (call $hold (i32.const 900) (i32.const 3)))
  (func (export "holdEvery7") (result i32) (call $hold (i32.const 900) (i32.const 7)))
  (func (export "holdEvery20") (result i32) (call $hold (i32.const 900) (i32.const 20)))
  (func (export "holdAt") (param i32) (param i32) (result i32)
    (call $hold (i32.and (local.get 0) (i32.const 511)) (i32.add (i32.and (local.get 1) (i32.const 15)) (i32.const 1))))
)
