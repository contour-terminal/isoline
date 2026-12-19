;; Sweeps over stacks of every depth from 0 to 199 frames of $down, each 35 items (2 parameters, 33 locals) at
;; its call: the sweep's items pass a multiple of SweepPollItems (4096) between two depths, where the frames
;; outnumber the items past it, so a stack map one item short, or one over, at each frame changes the Sweep
;; polls, and with them the steps, of some sweep of the run. At each depth 70 throws on an arena of 64
;; exceptions (the harness's limits) sweep at least once.
(module
  (tag $value (param i32))
  (func $down (param $depth i32) (param $throws i32) (result i32)
    (local i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (local i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (local $thrown i32)
    (if (local.get $depth)
      (then (return (i32.add (call $down (i32.sub (local.get $depth) (i32.const 1)) (local.get $throws))
                             (i32.const 1)))))
    (loop $again
      (block $caught (try_table (catch_all $caught) (throw $value (local.get $thrown))))
      (local.set $thrown (i32.add (local.get $thrown) (i32.const 1)))
      (br_if $again (i32.lt_u (local.get $thrown) (local.get $throws))))
    (local.get $thrown))
  (func (export "sweepEveryDepth") (result i32) (local $depth i32) (local $sum i32)
    (loop $deeper
      (local.set $sum (i32.add (local.get $sum) (call $down (local.get $depth) (i32.const 70))))
      (local.set $depth (i32.add (local.get $depth) (i32.const 1)))
      (br_if $deeper (i32.lt_u (local.get $depth) (i32.const 200))))
    (local.get $sum))
  (func (export "sweepAt") (param i32) (result i32)
    (call $down (i32.and (local.get 0) (i32.const 511)) (i32.const 130)))
)
