    { "branch of an if",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  branch v0:use L2 L3
B2:
  Mov32RI v3:def #1
  Jmp L4
B3:
  Mov32RI v2:def #2
  Jmp L4
B4:
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1
)text" },
    { "branch of a loop",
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
    { "branch compare",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  compare-branch #57 #12 v0:use v1:use L2 L3
B2:
  Mov32RI v4:def #1
  Jmp L4
B3:
  Mov32RI v3:def #2
  Jmp L4
B4:
  return v5:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1
)text" },
    { "branch compare immediate",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  compare-branch #60 #7 v0:use #1000 L2 L3
B2:
  Mov32RI v3:def #1
  Jmp L4
B3:
  Mov32RI v2:def #2
  Jmp L4
B4:
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1
)text" },
    { "branch zero test",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  compare-branch #66 #4 v0:use v0:use L3 L4
B3:
  Mov64RM v3:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v4:def v2:use
  poll v4:usedef v3:use #1 ?
  Jmp L2
B4:
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v2:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v0:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "branch and test",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  compare-branch #68 #5 v0:use #4 L2 L3
B2:
  Mov32RI v3:def #1
  Jmp L4
B3:
  Mov32RI v2:def #2
  Jmp L4
B4:
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1
)text" },
    { "branch float",
      R"text(B0:
  entry #1 #2 #6
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  float-compare-branch #314 #7 v1:use v0:use L2 L3
B2:
  Mov32RI v4:def #1
  Jmp L4
B3:
  Mov32RI v3:def #2
  Jmp L4
B4:
  return v5:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1
)text" },
    { "branch null test",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  compare-branch #70 #4 v0:use v0:use L2 L3
B2:
  Mov32RI v3:def #1
  Jmp L4
B3:
  Mov32RI v2:def #2
  Jmp L4
B4:
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1
)text" },
    { "trap",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  branch v0:use L2 L3
B2:
  trap #0
B3:
  Jmp L4
B4:
  return v0:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "trap if overflow",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v1:use v1:use
  trap-if #4 #1
  Mov64RI v3:def #-9223372036854775808
  Cmp64RR v0:use v3:use
  Setcc8R #4 v4:def
  Movzx32R8 v5:def v4:use
  Cmp64RI8 v1:use #-1
  Setcc8R #4 v6:def
  Movzx32R8 v7:def v6:use
  Mov64RR v8:def v5:use
  And32RR v8:usedef v7:use
  Test32RR v8:use v8:use
  trap-if #5 #2
  Test64RR v1:use v1:use
  trap-if #4 #1
  Mov64RR v9:def v0:use
  Mov64RI v10:def #-9223372036854775808
  Xor64RR v9:usedef v10:use
  Mov64RR v11:def v1:use
  Add64RI8 v11:usedef #1
  Or64RR v9:usedef v11:use
  trap-if #4 #2
  Mov64RR v12:def v0:use
  Cqo v12:use v13:def
  Idiv64R v1:use v12:usedef v13:usedef
  return v12:use #0 #0 #0 #0
constants:
register constants: 0x8000000000000000 0x8000000000000000
)text" },
    { "trap if zero divisor",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v1:use v1:use
  trap-if #4 #1
  Test32RR v1:use v1:use
  trap-if #4 #1
  Mov32RR v3:def v0:use
  Mov32RI v4:def #0
  Div32R v1:use v3:usedef v4:usedef
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "trap if null",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #10
  return v0:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "trap if in a loop",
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
