// SPDX-License-Identifier: Apache-2.0
// What arm64's old emitters of the context values and polls (Selector.cpp's emitRow() cases, emitLoadContext() and
// emitPoll()) selected for PollCases, captured before their rows were converted to steps (#541's L2) by
// Arm64Steps.captureOldPollFamilyEmissions at 977d365fc, since removed: each case's name, then labelledTextOf() its function.
// clang-format off
    { "load countdown",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
B L2
SubImmediateW vg4:d vg2:u #1 #0
CbnzW vg4:u L3
B L4
LdrX vg9:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg10:d pg32:u vg3:u
Poll vg10:ud vg9:u #1 ?6
B L2
StrX vg3:u [pg28,-,s1,x0,f0,c-,8]
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #5 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)text" },
    { "load memory",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg5:d vg6:u #4 #0
SubsX pg32:d vg5:u vg4:u
TrapIf #8 #4
AddX vg7:d vg3:u vg5:u
CselX vg8:d vg7:u pg32:u #9
LdurW vg9:d [vg8,-,s1,x0,f0,c-,-4]
Return vg9:u #0 #0 #0
)text" },
    { "load memory64",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg6:d #4 #1
AddsX vg5:d vg1:u vg6:u
CsinvX vg7:d vg5:u pg32:u #3
SubsX pg32:d vg7:u vg4:u
TrapIf #8 #4
AddX vg8:d vg3:u vg7:u
CselX vg9:d vg8:u pg32:u #9
LdurW vg10:d [vg9,-,s1,x0,f0,c-,-4]
Return vg10:u #0 #0 #0
)text" },
    { "load memory bound",
      R"text(Entry #1 #2 #2
OrrX vg0:d pg32:u pg15:u
B L1
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
UbfmX vg4:d vg3:u #16 #63
OrrW vg5:d pg32:u vg4:u
Return vg5:u #0 #0 #0
)text" },
    { "store countdown",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
B L2
SubImmediateW vg4:d vg2:u #1 #0
CbnzW vg4:u L3
B L4
LdrX vg11:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg12:d pg32:u vg3:u
Poll vg12:ud vg11:u #1 ?6
B L2
StrX vg3:u [pg28,-,s1,x0,f0,c-,8]
CallDirect #1 vg4:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg5:d #0 #0 #0
LdrX vg6:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg7:d vg8:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg9:d vg8:u #1 #0
AddImmediateX vg10:d vg7:u #5 #0
StpX vg10:u vg9:u [pg28,-,s1,x0,f0,c-,16]
Return vg5:u #0 #0 #0
)text" },
    { "trap countdown",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
B L2
SubsImmediateW pg32:d vg2:u #0 #0
TrapIf #0 #1 vg4:u
TrapIfZero vg2:u #1 #0 vg4:u
UdivW vg5:d vg3:u vg2:u
CbnzW vg5:u L3
B L4
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg11:d pg32:u vg4:u
Poll vg11:ud vg10:u #1 ?6
B L2
StrX vg4:u [pg28,-,s1,x0,f0,c-,8]
LdpX vg6:d vg7:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg8:d vg7:u #1 #0
AddImmediateX vg9:d vg6:u #6 #0
StpX vg9:u vg8:u [pg28,-,s1,x0,f0,c-,16]
Return vg5:u #0 #0 #0
)text" },
    { "countdown past entry",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg5:d #0 #0 #0
SubsImmediateX vg6:d vg4:u #1 #0
CselX vg7:d vg6:u vg4:u #2
AddW vg8:d vg2:u vg5:u
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #4 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg8:u #0 #0 #0
)text" },
    { "interrupt flag address",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
B L2
SubImmediateW vg4:d vg2:u #1 #0
CbnzW vg4:u L3
B L4
LdrX vg9:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg10:d pg32:u vg3:u
Poll vg10:ud vg9:u #1 ?6
B L2
StrX vg3:u [pg28,-,s1,x0,f0,c-,8]
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #5 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)text" },
    { "poll",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
B L2
SubImmediateW vg4:d vg2:u #1 #0
CbnzW vg4:u L3
B L4
LdrX vg9:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg10:d pg32:u vg3:u
Poll vg10:ud vg9:u #1 ?6
B L2
StrX vg3:u [pg28,-,s1,x0,f0,c-,8]
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #5 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)text" },
    { "poll countdown",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
B L2
SubImmediateW vg4:d vg2:u #1 #0
StrX vg3:u [pg28,-,s1,x0,f0,c-,8]
CallDirect #1 vg4:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg5:d #0 #0 #0
LdrX vg6:d [pg28,-,s1,x0,f0,c-,8]
CbnzW vg5:u L3
B L4
OrrX vg11:d pg32:u vg6:u
PollCountdown vg11:ud #1 ?6
B L2
LdpX vg7:d vg8:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg9:d vg8:u #1 #0
AddImmediateX vg10:d vg7:u #5 #0
StpX vg10:u vg9:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)text" },
// clang-format on
