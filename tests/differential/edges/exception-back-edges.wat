;; Landing pads into one loop from several call sites and clauses share the loop's exception back edge, one
;; block that polls at LoopBackEdge (tests/differential/exceptions/landing-pads-to-a-loop.wat). Each taken
;; edge must still charge its one step, as the reference's branch does: $spin never ends, so the step limit
;; (agreesOnTheEdges's, 10'000 steps) stops it, and the steps and globals at the trap say how many calls and
;; throws ran before it, which differ by an edge's charge.
;;
;; $f throws $a, $b or neither by its call count, so the pads of every call site and of every clause are
;; taken. The loop's parameter is the exnref last caught, a GC root passed through the shared block (its
;; parameter) into the header, and $held, a local of the loop's set, holds it through the body: so a root is
;; live across the shared poll in both lanes, and each throw's sweep must find it. $carry ends after 40
;; iterations; $spin only by the step limit.
(module
  (tag $a)
  (tag $b)
  (global $calls (export "calls") (mut i32) (i32.const 0))
  (global $caught (export "caught") (mut i32) (i32.const 0))
  (func $f
    (global.set $calls (i32.add (global.get $calls) (i32.const 1)))
    (if (i32.eqz (i32.rem_u (global.get $calls) (i32.const 3)))
      (then (throw $a)))
    (if (i32.eqz (i32.rem_u (global.get $calls) (i32.const 5)))
      (then (throw $b))))
  (func $body (param $limit i32) (result i32) (local $held exnref)
    (ref.null exn)
    (loop $l (param exnref)
      (local.set $held)
      (global.set $caught (i32.add (global.get $caught) (i32.const 1)))
      (if (i32.and (i32.ne (local.get $limit) (i32.const 0))
                   (i32.ge_u (global.get $caught) (local.get $limit)))
        (then (return (global.get $calls))))
      (block $none
        (try_table (catch_ref $a $l) (catch_all_ref $l) (catch_ref $b $l)
          (call $f)
          (call $f)
          (call $f)
          (call $f))
        (br $none))
      (local.get $held)
      (br $l))
    (unreachable))
  (func (export "carry") (result i32) (call $body (i32.const 40)))
  (func (export "spin") (result i32) (call $body (i32.const 0)))
)
