;; SPDX-License-Identifier: Apache-2.0
;;
;; The in-guest litmus7-style iteration harness of the T3 litmus rows (P21 D10, D16; Task 20): one agent of
;; one row of tests/threads/Litmus.hpp, run for many iterations on real threads with no host call and no
;; store entry between two of them, so that what the hardware reorders is what the guest sees.
;;
;; A template, not a module: LitmusHardware_test.cpp fills each placeholder, a name in double braces, for one
;; agent of one row:
;;   last        how many agents run the row, less one;
;;   results     the body's result list ("(result i32 i32)", or nothing);
;;   body        the agent's body (LitmusAgent::body), over the slot in $slot;
;;   locals      one i32 local $r<n> per result;
;;   store       the instructions that pop the results into the locals and store them at $out;
;;   outcome     an i32 expression of one iteration's outcome, over the slot in $slot and its results in
;;               $results: two bits per value, each through $field, every agent's results in agent order,
;;               then the final words.
;;
;; Its layout, in the three pages of env.mem:
;;   0             the barrier: its count (i32), at 4 its sense (i32), at 8 how many agents park (i32);
;;   histogram     one i64 count per outcome, 256 of them: what the host reads once every agent ended;
;;   outOfRange    one i64 count of the values that did not fit their two bits: a row's values are 0 to 3,
;;                 so any other is a wrong load (a wrong offset or width), counted rather than folded into
;;                 another outcome's bucket;
;;   slots         a batch's slots, one per iteration, each slotBytes long, fresh at the batch's start;
;;   results     each iteration's results: per slot 8 bytes for each of at most 4 agents, an i32 each.
;;
;; Each agent runs a batch's iterations one after the other, all agents together: a sense-reversing barrier
;; starts every iteration, so the agents' bodies run at the same time, each on that iteration's own slot. At
;; a batch's end agent 0 counts each iteration's outcome into the histogram and clears its slot, between two
;; more barriers, so that no agent starts the next batch on a slot not yet cleared.
(module
  (import "env" "mem" (memory 3 3 shared))

  ;; The layout, exported so that the host reads it from here alone.
  (global $histogram (export "histogram") i32 (i32.const 1024))
  (global (export "outcomes") i32 (i32.const 256))
  (global $outOfRange (export "outOfRange") i32 (i32.const 3072))
  (global (export "slotBytes") i32 (i32.const 128))
  (global $slots i32 (i32.const 65536))
  (global $slotBytes i32 (i32.const 128))
  (global $batch i32 (i32.const 512))
  (global $results i32 (i32.const 131072))
  (global $resultBytes i32 (i32.const 32))
  (global $agentResultBytes i32 (i32.const 8))

  ;; The row's agent.
  (func $body (param $slot i32) {{results}}
    {{body}})

  ;; One iteration: the body on $slot, and what it loaded stored at $out.
  (func $iteration (param $slot i32) (param $out i32) {{locals}}
    (call $body (local.get $slot))
    {{store}})

  ;; Waits until every agent arrived: the last one to arrive resets the count and flips the sense, which the
  ;; others spin on, and park on once they spun long enough (a loaded host may not run them all at once).
  ;; An agent parks only once it counted itself in at 8, which the last one reads after its flip: either it
  ;; sees the agent and wakes it, or the agent's wait sees the flip and does not park.
  ;; Returns the caller's new sense.
  (func $barrier (param $sense i32) (result i32) (local $spins i32)
    (local.set $sense (i32.xor (local.get $sense) (i32.const 1)))
    (if (i32.eq (i32.atomic.rmw.add (i32.const 0) (i32.const 1)) (i32.const {{last}}))
      (then
        (i32.atomic.store (i32.const 0) (i32.const 0))
        (i32.atomic.store (i32.const 4) (local.get $sense))
        (if (i32.atomic.load (i32.const 8))
          (then (drop (memory.atomic.notify (i32.const 4) (i32.const -1))))))
      (else
        (block $released
          (loop $spin
            (br_if $released (i32.eq (i32.atomic.load (i32.const 4)) (local.get $sense)))
            (local.set $spins (i32.add (local.get $spins) (i32.const 1)))
            (if (i32.ge_u (local.get $spins) (i32.const 4096))
              (then
                (drop (i32.atomic.rmw.add (i32.const 8) (i32.const 1)))
                (drop (memory.atomic.wait32 (i32.const 4)
                                            (i32.xor (local.get $sense) (i32.const 1))
                                            (i64.const 1000000)))
                (drop (i32.atomic.rmw.sub (i32.const 8) (i32.const 1)))))
            (br $spin)))))
    (local.get $sense))

  ;; One value of an outcome ({{outcome}} wraps each in it): itself when it fits two bits; otherwise 0, and
  ;; counted at $outOfRange for the host to fail on.
  (func $field (param $value i32) (result i32)
    (if (i32.le_u (local.get $value) (i32.const 3))
      (then (return (local.get $value))))
    (i64.store (global.get $outOfRange) (i64.add (i64.load (global.get $outOfRange)) (i64.const 1)))
    (i32.const 0))

  ;; Agent 0, at a batch's end: counts the outcome of each of its $count iterations, and clears its slot.
  (func $record (param $count i32) (local $j i32) (local $slot i32) (local $results i32) (local $bucket i32)
    (loop $each
      (local.set $slot (i32.add (global.get $slots) (i32.mul (local.get $j) (global.get $slotBytes))))
      (local.set $results (i32.add (global.get $results) (i32.mul (local.get $j) (global.get $resultBytes))))
      (local.set $bucket (i32.add (global.get $histogram) (i32.shl {{outcome}} (i32.const 3))))
      (i64.store (local.get $bucket) (i64.add (i64.load (local.get $bucket)) (i64.const 1)))
      (memory.fill (local.get $slot) (i32.const 0) (global.get $slotBytes))
      (br_if $each (i32.lt_u (local.tee $j (i32.add (local.get $j) (i32.const 1))) (local.get $count)))))

  ;; Runs $iterations iterations as agent $agent, in batches of at most $batch.
  (func (export "run") (param $agent i32) (param $iterations i32)
    (local $sense i32) (local $done i32) (local $count i32) (local $j i32)
    (loop $batches
      (local.set $count (select (global.get $batch)
                                (i32.sub (local.get $iterations) (local.get $done))
                                (i32.lt_u (global.get $batch) (i32.sub (local.get $iterations) (local.get $done)))))
      (local.set $j (i32.const 0))
      (loop $each
        (local.set $sense (call $barrier (local.get $sense)))
        (call $iteration
          (i32.add (global.get $slots) (i32.mul (local.get $j) (global.get $slotBytes)))
          (i32.add (i32.add (global.get $results) (i32.mul (local.get $j) (global.get $resultBytes)))
                   (i32.mul (local.get $agent) (global.get $agentResultBytes))))
        (br_if $each (i32.lt_u (local.tee $j (i32.add (local.get $j) (i32.const 1))) (local.get $count))))
      (local.set $sense (call $barrier (local.get $sense)))
      (if (i32.eqz (local.get $agent))
        (then (call $record (local.get $count))))
      (local.set $sense (call $barrier (local.get $sense)))
      (br_if $batches
        (i32.lt_u (local.tee $done (i32.add (local.get $done) (local.get $count))) (local.get $iterations)))))
)
