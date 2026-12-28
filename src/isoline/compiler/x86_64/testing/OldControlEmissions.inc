    { "jump of an if",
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
    { "jump of a loop",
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
    { "switch clamped",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  switch v0:use v2:early v3:early #2 #1 L2 L3 L4
B2:
  Jmp L7
B3:
  Jmp L6
B4:
  Jmp L5
B5:
  Mov32RI v4:def #2
  return v4:use #0 #0 #0 #0
B6:
  Mov32RI v5:def #1
  return v5:use #0 #0 #0 #0
B7:
  Mov32RI v6:def #3
  return v6:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1 0x3
)text" },
    { "switch branched",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  switch v0:use v2:early v3:early #2 #0 L2 L3 L4
B2:
  Jmp L7
B3:
  Jmp L6
B4:
  Jmp L5
B5:
  Mov32RI v4:def #2
  return v4:use #0 #0 #0 #0
B6:
  Mov32RI v5:def #1
  return v5:use #0 #0 #0 #0
B7:
  Mov32RI v6:def #3
  return v6:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1 0x3
)text" },
    { "switch bounded",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  And32RI8 v2:usedef #1
  switch v2:use v3:early v4:early #2 #2 L2 L3 L4
B2:
  Jmp L7
B3:
  Jmp L6
B4:
  Jmp L5
B5:
  Mov32RI v5:def #2
  return v5:use #0 #0 #0 #0
B6:
  Mov32RI v6:def #1
  return v6:use #0 #0 #0 #0
B7:
  Mov32RI v7:def #3
  return v7:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1 0x3
)text" },
    { "switch bounded off",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  And32RI8 v2:usedef #1
  switch v2:use v3:early v4:early #2 #2 L2 L3 L4
B2:
  Jmp L7
B3:
  Jmp L6
B4:
  Jmp L5
B5:
  Mov32RI v5:def #2
  return v5:use #0 #0 #0 #0
B6:
  Mov32RI v6:def #1
  return v6:use #0 #0 #0 #0
B7:
  Mov32RI v7:def #3
  return v7:use #0 #0 #0 #0
constants:
register constants: 0x2 0x1 0x3
)text" },
    { "switch of shared edges",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  switch v0:use v2:early v3:early #3 #1 L2 L2 L2 L3
B2:
  Jmp L5
B3:
  Jmp L4
B4:
  Mov32RI v4:def #3
  return v4:use #0 #0 #0 #0
B5:
  Mov32RI v5:def #1
  return v5:use #0 #0 #0 #0
constants:
register constants: 0x3 0x1
)text" },
    { "entry poll",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v2:def [v0+v0*1+0 x0 f0 m0 c-]
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "entry poll windows",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v2:def [v0+v0*1+0 x0 f0 m0 c-]
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
