;; Exnref parameters live across a loop whose body calls with them: the allocator keeps a root in a register
;; up to an edge and in its root cell past it, and the target block's first instruction is a call, a
;; safepoint. The root's cell holds it from its definition's store on (P5b Decision D16), so the edge moves
;; nothing into it; the compiled code once did, a store right before the safepoint, which the root-cell check
;; refused as ill-formed (machine-verifier), on every x86-64 tier: the live fuzzer's finding in run
;; 49141987994 (tests/differential/regressions/773094113281.wasm). The recursion ends at a depth of 3, and
;; the loop runs four times.
(module
  (type $t (func (param exnref exnref exnref)))
  (global $depth (mut i32) (i32.const 0))
  (func $host (param i32 i64) (result i32) (i32.const 0))
  (func $f (type $t) (param exnref exnref exnref) (local i32 i64 i32)
    global.get $depth
    i32.const 3
    i32.ge_u
    if
      return
    end
    global.get $depth
    i32.const 1
    i32.add
    global.set $depth
    i32.const 15
    i32.const 14
    i32.const 14
    i64.const 14
    call $host
    if (result exnref)
      local.get 0
      local.get 0
      local.get 0
      call $f
      local.get 0
      local.get 0
      local.get 0
      ref.null $t
      return_call_ref $t
    else
      local.get 0
    end
    i32.const 15
    i32.const 4
    local.set 5
    block
      loop
        local.get 5
        i32.const 1
        i32.sub
        local.set 5
        ref.func $g
        local.get 3
        local.get 0
        local.get 0
        local.get 0
        call $f
        local.get 3
        local.get 4
        call $host
        local.get 0
        local.get 1
        ref.null exn
        call $g
        drop
        drop
        drop
        local.get 5
        br_if 0
      end
    end
    drop
    drop
    drop
    drop)
  (func $g (type $t) (param exnref exnref exnref))
  (elem declare func $g)
  (func (export "run") (result i32)
    (call $f (ref.null exn) (ref.null exn) (ref.null exn))
    (global.get $depth)))
