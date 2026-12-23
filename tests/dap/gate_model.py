#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""An explicit-state model of the hand-over between the debug server's three threads: the reader, the session, the
guest (src/isoline/dap/detail/: Events, Gate, SessionLogic).

It found the hangs of the design before there was code. src/isoline/dap/GateWalk_test.cpp walks the code itself as
this script walks the model, with the same guests, and gate_model_test.py holds the script to finding the faults it
once found. Whoever changes the rules changes them here first.

Where the code is finer than the model: a `pause` is answered at once, and what is kept aside is the wish ('R' stands
for it here), until a stop is shown; where a thread is ready, the park is asked for anew. A park or the end takes the output before it
along. A pause requested before a breakpoint that is answered by Proceed is reported next. None of these adds a wait.

What is modelled:
- The session never waits for the gate. It takes one event at a time, in this order: flags first (the stream's
  end, the guest's end, the park), then a request, then output.
- The gate: notstarted, running, parked (at a stop or between turns), released, ended. Under its lock live
  `gatePark` (the session wants a park; read in betweenTurns()) and `ending`.
- The debugger's own request, `dbgPause` (requestPause()), is apart from the gate's flag: an instruction calls
  onStop() only for it or for a breakpoint. A park at a stop uses it up; a park between turns leaves it standing,
  so the next instruction stops for a pause nobody wants any more, which the session answers by Proceed.
- A request that needs the guest parked ('R') is kept aside (bound W; past it: `busy`), with gatePark and
  dbgPause set, and served at the park event, or at the end event without a guest.
- 'T' (terminate, disconnect) and the stream's end need no park: `ending` is set, requestPause() and
  IDebuggee::end() are called. From then on nothing parks; a parked guest is released to its end. The model takes
  the worst case for the interrupter: it ends an atomic wait, but running code ends only through onStop().
- Output never holds a thread: the sink takes bytes up to a bound (OC), then says Full; the guest's fiber waits for
  room, its thread still comes to betweenTurns(). Once the client is gone, output is dropped.
- The reader never waits: with the requests' bound reached it closes the stream.
- Guests: component (turns, waits, output, returns), component-busy (stays in guest code for ever), core (no
  turns; an atomic wait), core-busy, core-stuck (its atomic wait is never woken).

Checked: no state without a step but the end; the end can be reached from every state; a request kept aside
always has both flags set, or a park there, or a guest that is ending or ended.

Usage: gate_model.py KIND CAPACITY REQUESTS OUTPUTS STOPS     OUTPUTS -1: prints for ever
"""
import sys
from collections import deque, namedtuple

KIND = sys.argv[1]; C = int(sys.argv[2]); NREQ = int(sys.argv[3]); NOUT = int(sys.argv[4]); NSTOP = int(sys.argv[5])
COMPONENT = KIND.startswith('component'); BUSY = KIND.endswith('busy')
OC = 1   # output slots before the sink says Full
W = 2    # the waiting list's bound

S = namedtuple("S", "mb closed rleft gate gpc back gout stops outq gatePark dbgPause ending parkEv endEv waiting "
                    "shown endSeen xSeen started")
INIT = S((), False, NREQ, 'notstarted', 'notstarted', 'run', NOUT, NSTOP, 0, False, False, False, False, False, 0,
         False, False, False, False)


def guest_end(s):
    return s._replace(gate='ended', gpc='done', endEv=True, gatePark=False, dbgPause=False, parkEv=False)


def park_at_stop(s):
    return s._replace(gate='parked', gpc='parked', back='run', gatePark=False, dbgPause=False, parkEv=True)


def park_between_turns(s, back):
    return s._replace(gate='parked', gpc='parked', back=back, gatePark=False, parkEv=True)   # dbgPause stands


def steps(s):
    out = []
    # ---- Reader: never waits.
    if not s.closed:
        if s.rleft > 0:
            if len(s.mb) < C:
                for kind in "RCT":
                    out.append((f"reader: puts {kind}", s._replace(mb=s.mb + (kind,), rleft=s.rleft - 1)))
            else:
                out.append(("reader: too many requests wait, closes the stream", s._replace(closed=True, rleft=0)))
        else:
            out.append(("reader: the stream ends", s._replace(closed=True)))

    # ---- Guest (each step under the gate's lock).
    g = s.gpc
    if g == 'run':
        # onStop() is called only for the debugger's request or a breakpoint.
        if s.dbgPause:
            out.append(("guest: onStop(Pause)" + (", ending -> ends" if s.ending else " -> parks"),
                        guest_end(s) if s.ending else park_at_stop(s)))
        if s.stops > 0:
            t = s._replace(stops=s.stops - 1)
            out.append(("guest: onStop(Breakpoint)" + (", ending -> ends" if s.ending else " -> parks"),
                        guest_end(t) if s.ending else park_at_stop(t)))
        if not BUSY:
            if COMPONENT:
                if s.gout != 0:
                    left = s.gout - 1 if s.gout > 0 else s.gout
                    if s.outq < OC:
                        out.append(("guest: writes, sink has room", s._replace(outq=s.outq + 1, gout=left)))
                    else:
                        out.append(("guest: writes, sink is Full, its fiber waits for room", s._replace(gpc='waitroom')))
                out.append(("guest: waits for the host, or yields", s._replace(gpc='hostwait')))
            else:
                out.append(("guest: memory.atomic.wait", s._replace(gpc='atomwait')))
            if s.gout == 0:
                out.append(("guest: returns", guest_end(s)))
    elif g in ('hostwait', 'waitroom'):   # between turns of a component's store
        if s.ending:
            out.append(("guest: betweenTurns() gives End; the unwinding's traps are no stops", guest_end(s)))
        else:
            if s.gatePark:
                out.append(("guest: betweenTurns(), park wanted -> parks", park_between_turns(s, g)))
            if g == 'hostwait':
                out.append(("guest: the host completes, or the thread is ready", s._replace(gpc='run')))
            elif s.outq < OC:
                out.append(("guest: roomAgain, the write completes", s._replace(gpc='run')))
    elif g == 'atomwait':
        if s.ending:
            out.append(("guest: the interrupter ends the wait", guest_end(s)))
        if KIND != 'core-stuck':
            out.append(("guest: woken by another thread", s._replace(gpc='run')))
    elif g == 'parked' and s.gate == 'released':
        if s.ending:
            out.append(("guest: released to its end", guest_end(s)))
        else:
            out.append(("guest: released, goes on", s._replace(gate='running', gpc=s.back)))

    # ---- Session: one event at a time, flags first, then a request, then output. It never waits for the gate.
    def end_guest(t):
        """Sets ending, calls requestPause() and IDebuggee::end(); a parked guest is released."""
        t = t._replace(ending=True, gatePark=False, dbgPause=True, shown=False)
        if t.gate == 'parked':
            t = t._replace(gate='released', parkEv=False)
        elif t.gate == 'notstarted':
            t = guest_end(t)
        return t

    if not s.started and not s.ending and s.gate == 'notstarted':
        out.append(("session: configurationDone, the guest starts", s._replace(started=True, gate='running', gpc='run')))
    flags = []
    if s.closed and not s.mb and not s.xSeen:
        flags.append(("session: the stream ended: ending, requestPause(), end()", end_guest(s._replace(xSeen=True))))
    if s.endEv:
        flags.append(("session: end event, serves the list without a guest, exited and terminated",
                      s._replace(endEv=False, waiting=0, endSeen=True)))
    if s.parkEv and s.gate == 'parked' and not s.shown:
        t = s._replace(parkEv=False, waiting=0)
        flags.append(("session: park event, serves the list, shows the stop", t._replace(shown=True)))
        flags.append(("session: park event, serves the list, releases (Proceed; a stale pause too)",
                      t._replace(gate='released')))
    if flags:
        out += flags
    elif s.mb:
        e, rest = s.mb[0], s.mb[1:]
        t = s._replace(mb=rest)
        if e == 'R':
            if s.ending or s.gate in ('notstarted', 'ended') or s.shown:
                out.append(("session: R served at once (no guest runs, or a stop is shown)", t))
            elif s.waiting == W:
                out.append(("session: R answered `busy`", t))
            else:
                out.append(("session: R kept aside, park wanted, requestPause(), wake()",
                            t._replace(waiting=s.waiting + 1, gatePark=True, dbgPause=True)))
        elif e == 'C':
            if s.shown:
                out.append(("session: continue, releases", t._replace(shown=False, gate='released')))
            else:
                out.append(("session: continue refused (notStopped)", t))
        else:
            out.append(("session: terminate or disconnect: ending, requestPause(), end()", end_guest(t)))
    elif s.outq > 0:
        out.append(("session: sends output (or drops it, the client gone)", s._replace(outq=s.outq - 1)))
    return out


def done(s):
    return s.gpc == 'done' and s.endSeen and s.xSeen and not s.mb and s.waiting == 0 and s.outq == 0


seen = {INIT: None}; q = deque([INIT]); dead = None; succ = {}
while q:
    s = q.popleft()
    nxt = [(l, t) for (l, t) in steps(s) if t != s]
    succ[s] = [t for _, t in nxt]
    if not nxt and not done(s) and dead is None:
        dead = s
    for l, t in nxt:
        if t not in seen:
            seen[t] = (s, l); q.append(t)

pred = {}
for s, ts in succ.items():
    for t in ts:
        pred.setdefault(t, []).append(s)
can = {s for s in seen if done(s)}; q = deque(can)
while q:
    t = q.popleft()
    for p in pred.get(t, []):
        if p not in can:
            can.add(p); q.append(p)
stuck = next((s for s in seen if s not in can), None)
lost = next((s for s in seen if s.waiting > 0 and not ((s.gatePark and s.dbgPause) or s.gate in ('parked', 'ended')
                                                        or s.ending or s.endEv)), None)


def show(s, what):
    trace = []; cur = s
    while seen[cur] is not None:
        p, l = seen[cur]; trace.append(l); cur = p
    print(what, "after:")
    for l in reversed(trace):
        print("  ", l)
    print("   ->", s)


print(f"{KIND} capacity={C} requests={NREQ} outputs={NOUT} stops={NSTOP}: {len(seen)} states, "
      f"{sum(1 for s in seen if done(s))} ends")
if dead is not None:
    show(dead, "DEADLOCK"); sys.exit(1)
if lost is not None:
    show(lost, "A REQUEST WAITS FOR A PARK NOBODY ASKED FOR"); sys.exit(1)
if stuck is not None:
    show(stuck, "NO WAY TO THE END"); sys.exit(1)
print("no deadlock; the end is reachable from every state")
