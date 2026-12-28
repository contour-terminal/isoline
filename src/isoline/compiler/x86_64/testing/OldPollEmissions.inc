    { "load countdown",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  Mov64RR v4:def v2:use
  Sub32RI8 v4:usedef #1
  branch v4:use L3 L4
B3:
  Mov64RM v5:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v6:def v3:use
  poll v6:usedef v5:use #1 ?
  Jmp L2
B4:
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "load memory",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-4 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "store countdown",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  Mov64RR v4:def v2:use
  Sub32RI8 v4:usedef #1
  branch v4:use L3 L4
B3:
  Mov64RM v7:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v8:def v3:use
  poll v8:usedef v7:use #1 ?
  Jmp L2
B4:
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  call-direct #1 #0 #0 v4:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v5:def #0 #0 #0
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "trap countdown",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  Test32RR v1:use v1:use
  trap-if #4 #1 v4:use
  Test32RR v1:use v1:use
  trap-if #4 #1 v4:use
  Mov32RR v5:def v3:use
  Mov32RI v6:def #0
  Div32R v1:use v5:usedef v6:usedef
  branch v5:use L3 L4
B3:
  Mov64RM v7:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v8:def v4:use
  poll v8:usedef v7:use #1 ?
  Jmp L2
B4:
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v4:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v5:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "countdown past entry",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v4:def #0 #0 #0
  Mov64RR v5:def v3:use
  Sub64RI8 v5:usedef #1
  Cmovcc64RR #2 v5:usedef v3:use
  Lea32RM v6:def [v2+v4*1+0 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v6:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "interrupt flag address",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  Mov64RR v4:def v2:use
  Sub32RI8 v4:usedef #1
  branch v4:use L3 L4
B3:
  Mov64RM v5:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v6:def v3:use
  poll v6:usedef v5:use #1 ?
  Jmp L2
B4:
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "poll",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  Mov64RR v4:def v2:use
  Sub32RI8 v4:usedef #1
  branch v4:use L3 L4
B3:
  Mov64RM v5:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v6:def v3:use
  poll v6:usedef v5:use #1 ?
  Jmp L2
B4:
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "poll countdown",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  Mov64RR v4:def v2:use
  Sub32RI8 v4:usedef #1
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  call-direct #1 #0 #0 v4:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v5:def #0 #0 #0
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  branch v5:use L3 L4
B3:
  Mov64RR v7:def v6:use
  poll-countdown v7:usedef #1 ?
  Jmp L2
B4:
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
