;; Forty calls inside a try_table whose four clauses catch to the loop around it: 160 exception edges, each a
;; back edge into the loop. Each landing pad once polled at LoopBackEdge itself, and each poll's out-of-line
;; slow path kept every caller-saved register, so the function's code grew with its calls times its clauses
;; (some 480 bytes per pad on x86-64, 740 on its AVX-512 tier, whose slow path keeps xmm16 to xmm31 too) and
;; was refused ArtifactTooLarge on every target, while the reference ran it: the live fuzzer's AVX-512 finding
;; (tests/differential/regressions/8.wasm and 9.wasm). The pads now jump to one block of the
;; loop that polls, so each taken edge still charges its step. $f throws on its first six calls, each caught
;; by the first clause, and run returns 6.
(module
  (tag $e)
  (global $thrown (mut i32) (i32.const 0))
  (func $f
    global.get $thrown
    i32.const 6
    i32.lt_u
    if
      global.get $thrown
      i32.const 1
      i32.add
      global.set $thrown
      throw $e
    end
  )
  (func (export "run") (result i32)
    loop $l
      try_table (catch $e $l) (catch_all $l) (catch $e $l) (catch_all $l)
        call $f call $f call $f call $f call $f call $f call $f call $f call $f call $f
        call $f call $f call $f call $f call $f call $f call $f call $f call $f call $f
        call $f call $f call $f call $f call $f call $f call $f call $f call $f call $f
        call $f call $f call $f call $f call $f call $f call $f call $f call $f call $f
      end
    end
    global.get $thrown
  )
)
