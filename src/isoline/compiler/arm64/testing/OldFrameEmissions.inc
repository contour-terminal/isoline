// SPDX-License-Identifier: Apache-2.0
// What arm64's C++ emitters of the frame's rows (FunctionSelection::adjustFrameCounts(), emitRow()'s EntryCharge)
// selected for FrameCases, captured before their rows were converted to steps (#541's L3) by
// Arm64Steps.captureOldFrameFamilyEmissions at 716eb284b, since removed: each case's function as text, its frame charged or only checked, by the
// prologue or away from the entry, and given back, at costs of each form of the arithmetic's operand.
// clang-format off
    { "charge at entry",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #6 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "check at entry",
      R"text(Entry #1 #2 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Return vg1:u #0 #0 #0
)text" },
    { "charge at entry of a constant",
      R"text(Entry #1 #1 #5003
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
MoveConstant vg9:d #5003 #1
AddX vg8:d vg5:u vg9:u
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "charge",
      R"text(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B L1
LdpX vg1:d vg2:d [pg28,-,s1,x0,f0,c-,16]
SubsImmediateW vg3:d vg2:u #1 #0
TrapIf #3 #11
SubsImmediateX vg4:d vg1:u #6 #0
TrapIf #3 #11
StpX vg4:u vg3:u [pg28,-,s1,x0,f0,c-,16]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,8]
CallDirect #1 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg6:d #0 #0 #0
SubsImmediateX vg7:d vg5:u #1 #0
CselX vg8:d vg7:u vg5:u #2
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #6 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg6:u #0 #0 #0
)text" },
    { "check",
      R"text(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B L1
LdpX vg1:d vg2:d [pg28,-,s1,x0,f0,c-,16]
SubsImmediateW vg3:d vg2:u #1 #0
TrapIf #3 #11
SubsImmediateX vg4:d vg1:u #6 #0
TrapIf #3 #11
LdrX vg5:d [pg28,-,s1,x0,f0,c-,8]
Return vg0:u #0 #0 #0
)text" },
    { "charge shifted",
      R"text(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B L1
LdpX vg1:d vg2:d [pg28,-,s1,x0,f0,c-,16]
SubsImmediateW vg3:d vg2:u #1 #0
TrapIf #3 #11
SubsImmediateX vg4:d vg1:u #2 #1
TrapIf #3 #11
StpX vg4:u vg3:u [pg28,-,s1,x0,f0,c-,16]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,8]
CallDirect #1 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg6:d #0 #0 #0
SubsImmediateX vg7:d vg5:u #1 #0
CselX vg8:d vg7:u vg5:u #2
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #2 #1
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg6:u #0 #0 #0
)text" },
    { "check shifted",
      R"text(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B L1
LdpX vg1:d vg2:d [pg28,-,s1,x0,f0,c-,16]
SubsImmediateW vg3:d vg2:u #1 #0
TrapIf #3 #11
SubsImmediateX vg4:d vg1:u #2 #1
TrapIf #3 #11
LdrX vg5:d [pg28,-,s1,x0,f0,c-,8]
Return vg0:u #0 #0 #0
)text" },
    { "charge constant",
      R"text(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B L1
LdpX vg1:d vg2:d [pg28,-,s1,x0,f0,c-,16]
SubsImmediateW vg3:d vg2:u #1 #0
TrapIf #3 #11
MoveConstant vg5:d #5003 #1
SubsX vg4:d vg1:u vg5:u
TrapIf #3 #11
StpX vg4:u vg3:u [pg28,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg28,-,s1,x0,f0,c-,8]
CallDirect #1 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0
SubsImmediateX vg8:d vg6:u #1 #0
CselX vg9:d vg8:u vg6:u #2
LdpX vg10:d vg11:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg12:d vg11:u #1 #0
MoveConstant vg14:d #5003 #1
AddX vg13:d vg10:u vg14:u
StpX vg13:u vg12:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "check constant",
      R"text(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B L1
LdpX vg1:d vg2:d [pg28,-,s1,x0,f0,c-,16]
SubsImmediateW vg3:d vg2:u #1 #0
TrapIf #3 #11
MoveConstant vg5:d #5003 #1
SubsX vg4:d vg1:u vg5:u
TrapIf #3 #11
LdrX vg6:d [pg28,-,s1,x0,f0,c-,8]
Return vg0:u #0 #0 #0
)text" },
    { "release",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #6 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "release shifted",
      R"text(Entry #1 #1 #8192
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #2 #1
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "release constant",
      R"text(Entry #1 #1 #5003
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
MoveConstant vg9:d #5003 #1
AddX vg8:d vg5:u vg9:u
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
// clang-format on
