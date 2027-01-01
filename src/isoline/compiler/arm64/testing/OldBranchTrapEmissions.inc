// SPDX-License-Identifier: Apache-2.0
// What arm64's old emitters of a branch on a register, a bit, a zero test, a comparison and a float ordering, a
// trap and a trap_if (Selector.cpp's emitRow() cases and emitTrapIf()) selected for BranchTrapCases, captured
// before their rows were converted to steps (#541's L1) by Arm64Steps.captureOldControlFamilyEmissions at 5e00982f3, since removed: each
// case's name, then labelledTextOf() its function.
// TrapIfZeroSubject names its index's width since #576.
// clang-format off
    { "branch on a register",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CbnzW vg1:u L2
B L3
MoveConstant vg3:d #5 #0
B L4
MoveConstant vg2:d #6 #0
B L4
Return vg4:u #0 #0 #0
)text" },
    { "branch on a bit",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Tbnz vg1:u #3 L2
B L3
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
B L4
MoveConstant vg2:d #0 #0
Return vg2:u #0 #0 #0
)text" },
    { "branch on a wrapped bit",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Tbnz vg1:u #4 L2
B L3
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
B L4
MoveConstant vg2:d #0 #0
Return vg2:u #0 #0 #0
)text" },
    { "branch on a clear bit",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Tbz vg1:u #2 L2
B L3
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
B L4
MoveConstant vg2:d #0 #0
Return vg2:u #0 #0 #0
)text" },
    { "branch on a high bit",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Tbnz vg1:u #32 L2
B L3
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
B L4
MoveConstant vg2:d #0 #0
Return vg2:u #0 #0 #0
)text" },
    { "branch on zero",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CbzW vg1:u L2
B L3
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
B L4
MoveConstant vg2:d #0 #0
Return vg2:u #0 #0 #0
)text" },
    { "branch on a wide zero",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CbzX vg1:u L2
B L3
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
B L4
MoveConstant vg2:d #0 #0
Return vg2:u #0 #0 #0
)text" },
    { "branch on non-zero",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CbnzX vg1:u L2
B L3
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
B L4
MoveConstant vg2:d #0 #0
Return vg2:u #0 #0 #0
)text" },
    { "branch on a comparison",
      R"text(Entry #1 #2 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
SubsW pg32:d vg1:u vg2:u
BCond #11 L2
B L3
MoveConstant vg5:d #1 #0
Return vg5:u #0 #0 #0
B L4
SubsImmediateW pg32:d vg1:u #10 #0
BCond #8 L5
B L6
MoveConstant vg4:d #2 #0
Return vg4:u #0 #0 #0
B L7
MoveConstant vg3:d #0 #0
Return vg3:u #0 #0 #0
)text" },
    { "branch on an ordering",
      R"text(Entry #1 #2 #7
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
FmovD vf2:d pf1:u
FmovD vf3:d pf2:u
B L1
FcmpD vf1:u vf2:u
BCond #4 L2
B L3
MoveConstant vg7:d #1 #0
Return vg7:u #0 #0 #0
B L4
FmovSImmediate vf4:d #112
FcmpS vf3:u vf4:u
BCond #0 L5
B L6
MoveConstant vg6:d #2 #0
Return vg6:u #0 #0 #0
B L7
MoveConstant vg5:d #0 #0
Return vg5:u #0 #0 #0
)text" },
    { "trap",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CbnzW vg1:u L2
B L3
Trap #0
B L4
MoveConstant vg2:d #1 #0
Return vg2:u #0 #0 #0
)text" },
    { "trap in a loop",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
B L2
SubsImmediateW pg32:d vg2:u #7 #0
BCond #0 L3
B L4
Trap #0 vg3:u
B L5
SubImmediateW vg4:d vg2:u #1 #0
CbnzW vg4:u L6
B L7
LdrX vg9:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg10:d pg32:u vg3:u
Poll vg10:ud vg9:u #1 ?6
B L2
StrX vg3:u [pg28,-,s1,x0,f0,c-,8]
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #6 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)text" },
    { "trap_if of a truncation",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
FcmpS vf1:u vf1:u
CsincW vg2:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg2:u #0 #0
TrapIf #1 #3
MoveConstant vg4:d #3472883713 #0
FmovSW vf3:d vg4:u
MoveConstant vg6:d #1325400064 #0
FmovSW vf5:d vg6:u
FcmpS vf1:u vf3:u
CsincW vg7:d pg32:u pg32:u #13
FcmpS vf1:u vf5:u
CsincW vg8:d pg32:u pg32:u #5
AndW vg9:d vg7:u vg8:u
SubsImmediateW pg32:d vg9:u #0 #0
TrapIf #0 #2
FcmpS vf1:u vf1:u
TrapIf #6 #3
MoveConstant vg11:d #3472883713 #0
FmovSW vf10:d vg11:u
FcmpS vf1:u vf10:u
TrapIf #9 #2
MoveConstant vg13:d #1325400064 #0
FmovSW vf12:d vg13:u
FcmpS vf1:u vf12:u
TrapIf #10 #2
FcvtzsWS vg14:d vf1:u
Return vg14:u #0 #0 #0
)text" },
    { "trap_if of a signature",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg1:u
SubsX pg32:d vg5:u vg4:u
TrapIfSubject #2 #6 vg5:u
AddShiftedX vg6:d vg3:u vg5:u #0 #4
CselX vg7:d vg6:u pg32:u #3
LdurX vg8:d [vg7,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg8:u #7 vg1:u #0
LdrW vg9:d [vg8,-,s1,x0,f0,c-,16]
LdrX vg10:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg11:d [vg10,-,s1,x0,f0,c-,0]
SubsW pg32:d vg9:u vg11:u
TrapIf #1 #8
OrrX vg12:d pg32:u pg27:u
CallDispatched vg8:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg13:d #0 #0 #0 #1 #0 #0
RestoreInstanceContext vg12:u
LdrX vg14:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg15:d vg16:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg17:d vg16:u #1 #0
AddImmediateX vg18:d vg15:u #4 #0
StpX vg18:u vg17:u [pg28,-,s1,x0,f0,c-,16]
Return vg13:u #0 #0 #0
)text" },
    { "trap_if of a division",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
SubsImmediateW pg32:d vg2:u #0 #0
TrapIf #0 #1
MoveConstant vg3:d #2147483648 #0
SubsW pg32:d vg1:u vg3:u
CsincW vg4:d pg32:u pg32:u #1
AddsImmediateW pg32:d vg2:u #1 #0
CsincW vg5:d pg32:u pg32:u #1
AndW vg6:d vg4:u vg5:u
SubsImmediateW pg32:d vg6:u #0 #0
TrapIf #1 #2
TrapIfZero vg2:u #1 #0
AddsImmediateW pg32:d vg2:u #1 #0
CselW vg7:d vg1:u pg32:u #0
SubsImmediateW pg32:d vg7:u #1 #0
TrapIf #6 #2
SdivW vg8:d vg1:u vg2:u
Return vg8:u #0 #0 #0
)text" },
    { "trap_if compare of a truncation",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
FcmpS vf1:u vf1:u
CsincW vg2:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg2:u #0 #0
TrapIf #1 #3
MoveConstant vg4:d #3472883713 #0
FmovSW vf3:d vg4:u
MoveConstant vg6:d #1325400064 #0
FmovSW vf5:d vg6:u
FcmpS vf1:u vf3:u
CsincW vg7:d pg32:u pg32:u #13
FcmpS vf1:u vf5:u
CsincW vg8:d pg32:u pg32:u #5
AndW vg9:d vg7:u vg8:u
SubsImmediateW pg32:d vg9:u #0 #0
TrapIf #0 #2
FcmpS vf1:u vf1:u
TrapIf #6 #3
MoveConstant vg11:d #3472883713 #0
FmovSW vf10:d vg11:u
FcmpS vf1:u vf10:u
TrapIf #9 #2
MoveConstant vg13:d #1325400064 #0
FmovSW vf12:d vg13:u
FcmpS vf1:u vf12:u
TrapIf #10 #2
FcvtzsWS vg14:d vf1:u
Return vg14:u #0 #0 #0
)text" },
// clang-format on
