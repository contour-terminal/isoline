# A loop back edge's poll in three instructions

Status: approved by the owner's instruction of 2026-12-30 ("the best performance possible"). Part of #576: the bare
`context.get` and get-and-set loops miss their bars because of this poll, not because of the slot access.

## Goal

A back edge's poll tests the interrupt, charges a step and tests the step limit. It takes four instructions and two
branches; Wasmtime's epoch check takes three and one, and charges nothing. Bring ours to three and one on arm64 and
x86-64, with every rule that a guest or an embedder can observe unchanged.

## Decision: the interrupt word is the amount to subtract

`runtime::Interrupter` holds one 64-bit atomic, the **step word**: **1 while running, 2^64 - 1 once interrupted**. A back
edge loads it, subtracts it from the countdown, and leaves the fast path where the countdown was lower than or the same
as the word. The word's address is what `ExecutionState::interruptFlag` holds, in the register the flag's address had.

| | before | now |
|---|---|---|
| arm64 | `ldrb w16, [flag]; cbnz w16, slow; cbz c, slow; sub c, c, #1` | `ldr x16, [flag]; subs c, c, x16; b.ls slow` |
| x86-64 | `cmp byte [flag], 0; jne slow; sub c, 1; jb exhausted` | `mov rax, [flag]; sub c, rax; jbe slow` |

The slow path first adds the same register back, which restores the countdown exactly (modulo 2^64), and is then the path
it was: store the countdown, keep the registers, call `PollSlow`.

| state, countdown `c` before the poll | the test | what happens |
|---|---|---|
| running, `c` >= 2 | higher | goes on with `c - 1` |
| running, `c` = 1 | same | slow path: `PollSlow` charges the last step, and the loop goes on with 0 |
| running, `c` = 0: spent, or lent by an observed store | lower | slow path: observer, interrupt, limit, in the order they had |
| interrupted, any `c` | lower or same as 2^64 - 1, always | slow path: `Interrupted`, no step charged |

A site that charges nothing (`StepCharge::None`, the `Atomic` poll) makes the same test and takes nothing: `subs xzr, c, x16`
and `cmp c, rax`. Its slow path adds nothing back.

### Rules the implementation must keep

1. **`b.ls` and `jbe`, never `b.lo` and `jb`.** At `c` = 2^64 - 1, the default step limit, an interrupted word equals the
   countdown. Without the "same" case the poll would miss the interrupt and leave a countdown of 0. The price is one
   slow path more per budget, at its last step.
2. **The undo adds the register, never the word loaded again.** The word may change after the subtraction: 1 would have
   been taken and 2^64 - 1 given back.
3. **The undo is unconditional** at a charging site, since one branch now takes every reason to the slow path.
4. **Not `sub c, [flag]; jbe slow` on x86-64**, which is one instruction less. What was taken is then unknown, and cannot be
   told at the ends of the range: 0 less 1 and 2^64 - 2 less 2^64 - 1 are both 2^64 - 1.

### Other readers of the word

Function entries, tail entries, `PollStored`, the typed host adapters, inline allocation, array copies and x86-64's bulk
memory operations combine the interrupt with other tests and keep a byte test of their own. They read the word's **most
significant byte, at offset 7**: 0 while running, 0xFF once interrupted. (Offset 0 would be wrong: it is 1 while running.) Both
targets are little endian, and `Interrupter::InterruptByteOffset` is the one constant that says so. C++ readers load the word.

## The contract

- **Steps and limits.** Every edge charges one step as before, and the undo runs before anything reads the countdown.
- **An interrupt during a poll.** The word is read once. Test, subtraction and undo use that one value, so a change in
  between is seen at the next edge.
- **Memory order.** The plain load is a hint, and `Store::poll()` decides with an acquire load, as before. Both read the
  same atomic, so a slow path entered for an interrupt must see it. A byte flag and a separate step word would lose this.
- **Latency.** The word is tested at every edge that tested the flag. Edges a callee's entry poll covers do not change.
- **`interrupt()`** is one release store to a lock-free atomic: wait-free and async-signal-safe, now 64 bits wide.
- **Observers.** An observed store lends 0 steps, and 0 always takes the slow path.
- **Fibers.** No new state. The word's address is as stable as the flag's was.
- **Machine flags.** The arm64 fast path now writes NZCV. The poll's slow path always clobbered them, the x86-64 poll always
  wrote its own, and a folded comparison is emitted where it is used, so nothing keeps flags across a poll.

## Stored objects

The code in an object now expects another meaning of the word `interruptFlag` points at. `ObjectFormatVersion` does not
change for it: it numbers the envelope and the payload's sections, which are the same, and an object is run only by the
build that compiled it (the build identity, a hash of the sources).

## Options rejected

| option | instructions, arm64 / x86-64 | why not |
|---|---|---|
| another thread makes the countdown run out | 2 / 2 | broken: the countdown is in a register, so the write is not seen, or is overwritten |
| poll by a page made unreadable, beside the countdown | 3 / 3 | no gain, and `interrupt()` becomes a system call |
| test the interrupt only every N edges | under 3 | breaks the latency rule |
| fuse the countdown with the loop's own condition (`ccmp`) | about 3 / none | saves a branch, no instruction, and the exit edge has to undo a charge |
| charge a loop of known round count in advance | 2 / 2 | possible later, and the only way found to beat Wasmtime; it needs a second copy of the loop, and the countdown recomputed at every exit |
| only move the poll's branches out of line | 4 / 4 | they already are |

**`b.hi header` at a loop's bottom.** Where the poll is a latch's last work, arm64 now emits `b.ls slow; b header`, as x86-64
always emitted `jb; jmp`. One `b.hi header` would do, but then the slow path has no place after the poll to come back to: it would
have to return to the header's block, the poll's expansion to take over the block's jump, and the branch layout to relax a
pseudo-instruction's branch to a block. That is a change of three layers for one direct branch, and the get and getset loops have
the poll at the top, where it changes nothing. Left out.

**The same form at function entries.** Built for arm64 on top of this change and measured (7 instructions to 6), then left
out: it is no gain that holds. Cycles against the four-instruction poll, median of paired runs, quartiles in brackets, on an M1 Max:

| guest | loop poll alone | with the entry form |
|---|---|---|
| shootout-ackermann (31 rounds) | 0.998 [0.987..1.019] | 1.028 [0.997..1.039] |
| shootout-ackermann (11 rounds) | 0.999 [0.950..1.003] | 1.037 [0.973..1.093] |
| shootout-fib2 (31 rounds) | 1.003 [0.990..1.019] | 1.008 [0.997..1.017] |
| micro-call (11 rounds) | 0.999 [0.993..1.002] | 0.976 [0.971..0.977] |
| shootout-ratelimit (25 rounds) | 1.000 [0.997..1.002] | 1.004 [1.003..1.007] |

Why ackermann loses is not known; it repeated in two series.

## Bars

The study before this design measured a tie with Wasmtime on arm64, not a win (`get`: 7.00 instructions and 0.332 ns against
7.00 and 0.331), so the bars of `get` and `getset` are:

- **instructions:** no more than Wasmtime's, enforced by `measure.py check`, `getset` on arm64 only;
- **time:** at most Wasmtime's plus the measured A/A spread, reported by `measure.py run`.

**On x86-64 `getset` misses the instruction bar**, so `check` reports it there and does not enforce it. Instructions per
iteration, read from the code both compilers generate (Wasmtime for `x86_64-unknown-linux-gnu`, Isoline for x86-64 macOS), not
run:

| loop | Isoline | Wasmtime 50.0.3 |
|---|---|---|
| `get` | 8 | 8 |
| `getset` | 9: `mov, sub, jbe`, then `mov, xor, mov`, then `lea, test, jne` | 7: `mov, cmp, jae`, then `xor dword ptr [slot], 0x10`, then `add, test, jne` |

Wasmtime makes the read, the change and the write one instruction. **Isoline gets no such fold:** in the benchmark's guest,
wasi-sdk's code reads the stack pointer and changes it at once in 42 places, and in all but this loop it keeps the new value in
a local (`local.tee`), where the fold does not apply. It would serve the benchmark alone.

**No CI job judges these two bars yet.** The `linux-arm64` job's CTest run includes `check`, but the job fetches no Wasmtime, and
without it `check` says that the two are not judged. No count is pinned either.

## Tests

- Step limits 1 to 16 around a loop whose countdown stays in a register: outcome and steps equal the reference's.
- An interrupt from another thread, at varying delays, with limits 2^64 - 1, 2^64 - 2, 2^63 and 2^63 - 1: the steps charged equal
  the iterations made.
- The poll's own instructions run with an interrupted word at a countdown of 2^64 - 1, on both architectures.
- A component thread that waits, resumes under a fresh budget and is then interrupted.
- The code goldens: past the new byte offset, only modules with loops change.
