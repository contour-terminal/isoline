// SPDX-License-Identifier: Apache-2.0
// x86-64's tail calls' selections (#541's L5) as their C++ selected them before they became steps, printed by
// X86_64Steps.captureOldTailCallEmissions at a870476d6, since removed.
    { "tail none",
      R"text(B0:
  entry #1 #1 #1
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #1
  tail-call-direct #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?
constants:
register constants:
)text" },
    { "tail one",
      R"text(B0:
  entry #1 #1 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #3
  tail-call-direct #1 #0 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?
constants:
register constants:
)text" },
    { "tail seven",
      R"text(B0:
  entry #1 #1 #13
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #13
  tail-call-direct #1 #0 #0 #0 v0:use v1:use v0:use #0 #0 #0 v2:use v3:use v4:use v3:use #0 #0 #0 #0 ?
constants:
register constants:
)text" },
    { "tail twenty",
      R"text(B0:
  entry #1 #1 #27
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #27
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MR [p0.4+-*1+8 x0 f0 m0 c-] v1:use
  MovupsMR [p0.4+-*1+16 x0 f0 m0 c-] v4:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v5:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v0:use
  MovsdMR [p0.4+-*1+48 x0 f0 m0 c-] v3:use
  tail-call-direct #1 #0 #0 #64 v0:use v1:use v5:use v0:use v1:use v5:use v2:use v3:use v4:use v2:use v3:use v4:use v2:use v3:use ?
constants:
register constants:
)text" },
    { "tail twenty windows",
      R"text(B0:
  entry #1 #1 #27
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #27
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MR [p0.4+-*1+8 x0 f0 m0 c-] v1:use
  MovupsMR [p0.4+-*1+16 x0 f0 m0 c-] v4:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v5:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v0:use
  MovsdMR [p0.4+-*1+48 x0 f0 m0 c-] v3:use
  tail-call-direct #1 #0 #0 #64 v0:use v1:use v5:use v0:use v1:use v5:use v2:use v3:use v4:use v2:use v3:use v4:use v2:use v3:use ?
constants:
register constants:
)text" },
    { "tail self",
      R"text(B0:
  entry #1 #1 #21
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  load-incoming-general v6:def #0
  load-incoming-general v7:def #8
  load-incoming-general v8:def #16
  load-incoming-general v9:def #24
  Jmp L1
B1:
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #21
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v3:use
  Mov64MR [p0.4+-*1+8 x0 f0 m0 c-] v2:use
  Mov64MR [p0.4+-*1+16 x0 f0 m0 c-] v1:use
  Mov64MR [p0.4+-*1+24 x0 f0 m0 c-] v0:use
  tail-call-direct #0 #1 #32 #32 v9:use v8:use v7:use v6:use v5:use v4:use #0 #0 #0 #0 #0 #0 #0 #0 ?
constants:
register constants:
)text" },
    { "tail results",
      R"text(B0:
  entry #1 #1 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #10
  tail-call-direct #1 #0 #0 #0 v0:use v1:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?
constants:
register constants:
)text" },
    { "tail incoming",
      R"text(B0:
  entry #1 #1 #21
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  load-incoming-general v6:def #0
  load-incoming-general v7:def #8
  load-incoming-general v8:def #16
  load-incoming-general v9:def #24
  load-incoming-general v10:def #32
  load-incoming-general v11:def #40
  Jmp L1
B1:
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #21
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v5:use
  Mov64MR [p0.4+-*1+8 x0 f0 m0 c-] v4:use
  tail-call-direct #1 #0 #48 #16 v11:use v10:use v9:use v8:use v7:use v6:use #0 #0 #0 #0 #0 #0 #0 #0 ?
constants:
register constants:
)text" },
    { "tail import",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  Mov64RM v4:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v7:def [-+v5*4+0 x0 f0 m0 c-]
  Lea64RM v8:def [v6+v7*8+0 x0 f0 m0 c-]
  tail-call-dispatched v8:use #0 #0 v0:use v1:use #0 #0 #0 #0 v2:use #0 #0 #0 #0 #0 #0 #0 ? #3 #0 #1 #3 #1
constants:
register constants:
)text" },
    { "tail import many",
      R"text(B0:
  entry #1 #1 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #15
  Mov64RM v5:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v8:def [-+v6*4+0 x0 f0 m0 c-]
  Lea64RM v9:def [v7+v8*8+0 x0 f0 m0 c-]
  tail-call-dispatched v9:use #0 #0 v0:use v1:use v0:use v1:use v0:use v1:use v2:use v3:use v2:use v3:use #0 #0 #0 #0 ? #10 #0 #1 #2 #3 #0 #1 #2 #3 #0 #1 #3
constants:
register constants:
)text" },
    { "tail import windows",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  Mov64RM v4:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v7:def [-+v5*4+0 x0 f0 m0 c-]
  Lea64RM v8:def [v6+v7*8+0 x0 f0 m0 c-]
  tail-call-dispatched v8:use #0 #0 v0:use v1:use #0 #0 #0 #0 v2:use #0 #0 #0 #0 #0 #0 #0 ? #3 #0 #1 #3 #1
constants:
register constants:
)text" },
    { "tail import many windows",
      R"text(B0:
  entry #1 #1 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #15
  Mov64RM v5:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v8:def [-+v6*4+0 x0 f0 m0 c-]
  Lea64RM v9:def [v7+v8*8+0 x0 f0 m0 c-]
  tail-call-dispatched v9:use #0 #0 v0:use v1:use v0:use v1:use v0:use v1:use v2:use v3:use v2:use v3:use #0 #0 #0 #0 ? #10 #0 #1 #2 #3 #0 #1 #2 #3 #0 #1 #3
constants:
register constants:
)text" },
    { "tail indirect",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  MovapsRR v1:def p1.0:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v4:def v0:use
  Mov64RM v5:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RR v6:def v4:use
  Shl64RI8 v6:usedef #4
  Lea64RM v7:def [v5+v6*1+0 x0 f0 m0 c-]
  Cmp64RM v4:use [v3+-*1+8 x0 f0 m0 c-]
  trap-if-subject #3 #6 v4:use
  Cmovcc64RM #3 v7:usedef k0.0
  Mov32RR v8:def v0:use
  Mov64RM v9:def [v7+-*1+8 x0 f0 m0 c-]
  Test64RR v9:use v9:use
  trap-if-subject #4 #7 v8:use
  Mov64RM v10:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v11:def [v10+-*1+0 x0 f0 m0 c-]
  Cmp32RM v11:use [v9+-*1+16 x0 f0 m0 c-]
  trap-if #5 #8
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  tail-call-dispatched v9:use #0 #0 v0:use #0 #0 #0 #0 #0 v1:use #0 #0 #0 #0 #0 #0 #0 ? #2 #0 #3 #0
constants: 0x0
register constants:
)text" },
    { "tail reference",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  MovapsRR v1:def p1.0:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Shl64RI8 v4:usedef #32
  Or64RI v4:usedef #1
  Mov64RM v5:def [p0.15+-*1+56 x0 f0 m0 c-]
  Test8RR v4:use v4:use
  trap-if #4 #9
  Mov64RR v6:def v4:use
  Shr64RI8 v6:usedef #32
  Lea64RM v7:def [-+v6*4+0 x0 f0 m0 c-]
  Lea64RM v8:def [v5+v7*8+0 x0 f0 m0 c-]
  Cmp32RM v6:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v8:usedef k0.0
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  tail-call-dispatched v8:use #0 #0 v0:use #0 #0 #0 #0 #0 v1:use #0 #0 #0 #0 #0 #0 #0 ? #2 #0 #3 #0
constants: 0x0
register constants:
)text" },
