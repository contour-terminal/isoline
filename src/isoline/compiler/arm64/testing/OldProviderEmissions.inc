    { "bound less thrice",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
SubImmediateX vg6:d vg5:u #1 #0
SubImmediateX vg7:d vg5:u #4 #0
OrrW vg8:d pg32:u vg1:u
AddX vg9:d vg4:u vg8:u
SubsX pg32:d vg7:u vg8:u
TrapIf #3 #4
CselX vg10:d vg9:u vg4:u #2
LdurW vg11:d [vg10,-,s1,x0,f0,c-,0]
OrrW vg12:d pg32:u vg2:u
AddX vg13:d vg4:u vg12:u
SubsX pg32:d vg7:u vg12:u
TrapIf #3 #4
CselX vg14:d vg13:u vg4:u #2
LdurW vg15:d [vg14,-,s1,x0,f0,c-,0]
AddW vg16:d vg11:u vg15:u
AddX vg17:d vg4:u vg8:u
SubsX pg32:d vg6:u vg8:u
TrapIf #3 #4
CselX vg18:d vg17:u vg4:u #2
LdurB vg19:d [vg18,-,s1,x0,f0,c-,0]
AddW vg20:d vg16:u vg19:u
Return vg20:u #0 #0 #0
)text" },
    { "bound less thrice unguarded",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg7:d vg6:u #4 #0
SubsX pg32:d vg7:u vg5:u
TrapIf #8 #4
LdrWRegister vg8:d [vg4,vg1,s1,x1,f0,c-,0]
OrrW vg10:d pg32:u vg2:u
AddImmediateX vg9:d vg10:u #4 #0
SubsX pg32:d vg9:u vg5:u
TrapIf #8 #4
LdrWRegister vg11:d [vg4,vg2,s1,x1,f0,c-,0]
AddW vg12:d vg8:u vg11:u
AddImmediateX vg13:d vg6:u #1 #0
SubsX pg32:d vg13:u vg5:u
TrapIf #8 #4
LdrBRegister vg14:d [vg4,vg1,s1,x1,f0,c-,0]
AddW vg15:d vg12:u vg14:u
Return vg15:u #0 #0 #0
)text" },
    { "bound less of sizes",
      R"text(Entry #1 #2 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
SubImmediateX vg6:d vg5:u #4 #0
SubImmediateX vg7:d vg5:u #8 #0
OrrW vg8:d pg32:u vg1:u
AddX vg9:d vg4:u vg8:u
SubsX pg32:d vg7:u vg8:u
TrapIf #3 #4
CselX vg10:d vg9:u vg4:u #2
Csdb
LdurX vg11:d [vg10,-,s1,x0,f0,c-,0]
OrrW vg12:d pg32:u vg2:u
AddX vg13:d vg4:u vg12:u
SubsX pg32:d vg6:u vg12:u
TrapIf #3 #4
CselX vg14:d vg13:u vg4:u #2
Csdb
LdurW vg15:d [vg14,-,s1,x0,f0,c-,0]
AddX vg16:d vg4:u vg12:u
SubsX pg32:d vg7:u vg12:u
TrapIf #3 #4
CselX vg17:d vg16:u vg4:u #2
Csdb
LdurX vg18:d [vg17,-,s1,x0,f0,c-,0]
AddX vg19:d vg15:u vg18:u
AddX vg20:d vg11:u vg19:u
Return vg20:u #0 #0 #0
)text" },
    { "bound less across blocks",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
SubImmediateX vg5:d vg4:u #4 #0
CbnzW vg1:u L2
B L3
OrrW vg11:d pg32:u vg1:u
AddX vg12:d vg3:u vg11:u
SubsX pg32:d vg5:u vg11:u
TrapIf #3 #4
CselX vg13:d vg12:u vg3:u #2
LdurW vg14:d [vg13,-,s1,x0,f0,c-,0]
Return vg14:u #0 #0 #0
B L4
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg7:d vg6:u #12 #0
SubsX pg32:d vg7:u vg4:u
TrapIf #8 #4
AddX vg8:d vg3:u vg7:u
CselX vg9:d vg8:u pg32:u #9
LdurW vg10:d [vg9,-,s1,x0,f0,c-,-4]
Return vg10:u #0 #0 #0
)text" },
    { "widened index twice",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg1:u
AddImmediateX vg6:d vg5:u #4 #0
SubsX pg32:d vg6:u vg4:u
TrapIf #8 #4
AddX vg7:d vg3:u vg6:u
CselX vg8:d vg7:u pg32:u #9
LdurW vg9:d [vg8,-,s1,x0,f0,c-,-4]
AddImmediateX vg10:d vg5:u #8 #0
SubsX pg32:d vg10:u vg4:u
TrapIf #8 #4
AddX vg11:d vg3:u vg10:u
CselX vg12:d vg11:u pg32:u #9
LdurW vg13:d [vg12,-,s1,x0,f0,c-,-4]
AddW vg14:d vg9:u vg13:u
Return vg14:u #0 #0 #0
)text" },
    { "widened index twice clamped",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
SubImmediateX vg5:d vg4:u #4 #0
OrrW vg6:d pg32:u vg1:u
AddX vg7:d vg3:u vg6:u
SubsX pg32:d vg5:u vg6:u
TrapIf #3 #4
CselX vg8:d vg7:u vg3:u #2
LdurW vg9:d [vg8,-,s1,x0,f0,c-,0]
AddImmediateX vg10:d vg6:u #8 #0
SubsX pg32:d vg10:u vg4:u
TrapIf #8 #4
AddX vg11:d vg3:u vg10:u
CselX vg12:d vg11:u pg32:u #9
LdurW vg13:d [vg12,-,s1,x0,f0,c-,-4]
AddW vg14:d vg9:u vg13:u
Return vg14:u #0 #0 #0
)text" },
    { "widened index written",
      R"text(Entry #1 #2 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AddW vg6:d vg1:u vg2:u
AddImmediateX vg7:d vg6:u #8 #0
SubsX pg32:d vg7:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg7:u
CselX vg9:d vg8:u pg32:u #9
LdurW vg10:d [vg9,-,s1,x0,f0,c-,-4]
AddW vg11:d vg1:u vg2:u
AddImmediateX vg12:d vg11:u #4 #0
SubsX pg32:d vg12:u vg5:u
TrapIf #8 #4
AddX vg13:d vg4:u vg12:u
CselX vg14:d vg13:u pg32:u #9
LdurW vg15:d [vg14,-,s1,x0,f0,c-,-4]
AddW vg16:d vg10:u vg15:u
Return vg16:u #0 #0 #0
)text" },
    { "widened index thrice",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg7:d vg6:u #4 #0
SubsX pg32:d vg7:u vg5:u
TrapIf #8 #4
LdrWRegister vg8:d [vg4,vg1,s1,x1,f0,c-,0]
OrrW vg10:d pg32:u vg2:u
AddImmediateX vg9:d vg10:u #4 #0
SubsX pg32:d vg9:u vg5:u
TrapIf #8 #4
LdrWRegister vg11:d [vg4,vg2,s1,x1,f0,c-,0]
AddW vg12:d vg8:u vg11:u
AddImmediateX vg13:d vg6:u #1 #0
SubsX pg32:d vg13:u vg5:u
TrapIf #8 #4
LdrBRegister vg14:d [vg4,vg1,s1,x1,f0,c-,0]
AddW vg15:d vg12:u vg14:u
Return vg15:u #0 #0 #0
)text" },
    { "widened index across blocks",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
CbnzW vg1:u L2
B L3
OrrW vg10:d pg32:u vg1:u
AddImmediateX vg11:d vg10:u #4 #0
SubsX pg32:d vg11:u vg4:u
TrapIf #8 #4
AddX vg12:d vg3:u vg11:u
CselX vg13:d vg12:u pg32:u #9
LdurW vg14:d [vg13,-,s1,x0,f0,c-,-4]
Return vg14:u #0 #0 #0
B L4
OrrW vg5:d pg32:u vg1:u
AddImmediateX vg6:d vg5:u #12 #0
SubsX pg32:d vg6:u vg4:u
TrapIf #8 #4
AddX vg7:d vg3:u vg6:u
CselX vg8:d vg7:u pg32:u #9
LdurW vg9:d [vg8,-,s1,x0,f0,c-,-4]
Return vg9:u #0 #0 #0
)text" },
    { "table view of table 0",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg1:u
SubsX pg32:d vg5:u vg4:u
TrapIf #2 #5
AddShiftedX vg6:d vg3:u vg5:u #0 #4
CselX vg7:d vg6:u pg32:u #3
LdurX vg8:d [vg7,-,s1,x0,f0,c-,0]
AndsImmediateX pg32:d vg8:u #255
CsincW vg9:d pg32:u pg32:u #1
LdrX vg10:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg11:d vg12:d [vg10,-,s1,x0,f0,c-,0]
OrrW vg13:d pg32:u vg1:u
SubsX pg32:d vg13:u vg12:u
TrapIf #2 #5
AddShiftedX vg14:d vg11:u vg13:u #0 #4
CselX vg15:d vg14:u pg32:u #3
LdurX vg16:d [vg15,-,s1,x0,f0,c-,0]
AndsImmediateX pg32:d vg16:u #255
CsincW vg17:d pg32:u pg32:u #1
AddW vg18:d vg9:u vg17:u
Return vg18:u #0 #0 #0
)text" },
    { "table view of table 1",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,16]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,8]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg1:u
SubsX pg32:d vg6:u vg5:u
TrapIf #2 #5
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
Csdb
LdurX vg9:d [vg8,-,s1,x0,f0,c-,0]
AndsImmediateX pg32:d vg9:u #255
CsincW vg10:d pg32:u pg32:u #1
Return vg10:u #0 #0 #0
)text" },
    { "table sizes",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
B L1
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,8]
OrrW vg3:d pg32:u vg2:u
LdrX vg4:d [pg27,-,s1,x0,f0,c-,16]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg6:d [vg5,-,s1,x0,f0,c-,8]
OrrW vg7:d pg32:u vg6:u
AddW vg8:d vg3:u vg7:u
Return vg8:u #0 #0 #0
)text" },
    { "dispatch rows of a call_ref",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #0 #0
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "dispatch rows of a call_ref unguarded",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg7:d vg5:u #32 #63
AddShiftedX vg8:d vg6:u vg7:u #0 #5
OrrX vg9:d pg32:u pg27:u
CallDispatched vg8:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg10:d #0 #0 #0 #1 #0 #0
RestoreInstanceContext vg9:u
LdrX vg11:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #4 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg10:u #0 #0 #0
)text" },
    { "dispatch rows of a call_ref barrier",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
Csdb
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #0 #0
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "dispatch rows of table.set",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg7:d vg8:d [vg6,-,s1,x0,f0,c-,0]
OrrW vg9:d pg32:u vg1:u
SubsX pg32:d vg9:u vg8:u
TrapIf #2 #5
AddShiftedX vg10:d vg7:u vg9:u #0 #4
CselX vg11:d vg10:u pg32:u #3
LdrX vg12:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg13:d [pg28,-,s1,x0,f0,c-,92]
SturX vg5:u [vg11,-,s1,x0,f0,c-,0]
UbfmX vg14:d vg5:u #32 #63
AddShiftedX vg15:d vg12:u vg14:u #0 #5
SubsX pg32:d vg14:u vg13:u
CselX vg16:d vg15:u pg32:u #3
UbfmX vg17:d vg5:u #0 #7
SubsImmediateX pg32:d vg17:u #1 #0
CselX vg18:d vg16:u pg32:u #0
SturX vg18:u [vg11,-,s1,x0,f0,c-,8]
Return #0 #0 #0 #0
)text" },
    { "dispatch rows of table.set unguarded",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg7:d vg8:d [vg6,-,s1,x0,f0,c-,0]
OrrW vg9:d pg32:u vg1:u
SubsX pg32:d vg9:u vg8:u
TrapIf #2 #5
AddShiftedX vg10:d vg7:u vg9:u #0 #4
LdrX vg11:d [pg28,-,s1,x0,f0,c-,56]
SturX vg5:u [vg10,-,s1,x0,f0,c-,0]
UbfmX vg12:d vg5:u #32 #63
AddShiftedX vg13:d vg11:u vg12:u #0 #5
UbfmX vg14:d vg5:u #0 #7
SubsImmediateX pg32:d vg14:u #1 #0
CselX vg15:d vg13:u pg32:u #0
SturX vg15:u [vg10,-,s1,x0,f0,c-,8]
Return #0 #0 #0 #0
)text" },
    { "checked array twice",
      R"text(Entry #1 #2 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrW vg6:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg7:d [vg4,-,s1,x0,f0,c-,16]
UbfmX vg8:d vg1:u #32 #63
SubW vg9:d vg8:u vg6:u
AddImmediateX vg10:d vg9:u #16 #0
SubsX pg32:d vg10:u vg7:u
TrapIf #8 #28
AddExtendedX vg11:d vg5:u vg8:u #2
LdrW vg12:d [vg11,-,s1,x0,f0,c-,8]
SubsW pg32:d vg2:u vg12:u
TrapIf #2 #23
CselW vg13:d vg2:u pg32:u #3
AddShiftedX vg14:d vg9:u vg13:u #0 #2
AddImmediateX vg15:d vg14:u #20 #0
SubsX pg32:d vg15:u vg7:u
TrapIf #8 #28
AddShiftedX vg16:d vg5:u vg13:u #0 #2
AddExtendedX vg17:d vg16:u vg8:u #2
LdurW vg18:d [vg17,-,s1,x0,f0,c-,16]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
CselW vg19:d vg3:u pg32:u #3
AddShiftedX vg20:d vg9:u vg19:u #0 #2
AddImmediateX vg21:d vg20:u #20 #0
SubsX pg32:d vg21:u vg7:u
TrapIf #8 #28
AddShiftedX vg22:d vg5:u vg19:u #0 #2
AddExtendedX vg23:d vg22:u vg8:u #2
LdurW vg24:d [vg23,-,s1,x0,f0,c-,16]
AddW vg25:d vg18:u vg24:u
Return vg25:u #0 #0 #0
)text" },
    { "checked array length after",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrW vg5:d [vg3,-,s1,x0,f0,c-,8]
LdrX vg6:d [vg3,-,s1,x0,f0,c-,16]
UbfmX vg7:d vg1:u #32 #63
SubW vg8:d vg7:u vg5:u
AddImmediateX vg9:d vg8:u #16 #0
SubsX pg32:d vg9:u vg6:u
TrapIf #8 #28
AddExtendedX vg10:d vg4:u vg7:u #2
LdrW vg11:d [vg10,-,s1,x0,f0,c-,8]
SubsW pg32:d vg2:u vg11:u
TrapIf #2 #23
CselW vg12:d vg2:u pg32:u #3
AddShiftedX vg13:d vg8:u vg12:u #0 #2
AddImmediateX vg14:d vg13:u #20 #0
SubsX pg32:d vg14:u vg6:u
TrapIf #8 #28
AddShiftedX vg15:d vg4:u vg12:u #0 #2
AddExtendedX vg16:d vg15:u vg7:u #2
LdurW vg17:d [vg16,-,s1,x0,f0,c-,16]
AddW vg18:d vg17:u vg11:u
Return vg18:u #0 #0 #0
)text" },
    { "checked array length",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
UbfmX vg6:d vg1:u #32 #63
SubW vg7:d vg6:u vg4:u
AddImmediateX vg8:d vg7:u #16 #0
SubsX pg32:d vg8:u vg5:u
TrapIf #8 #28
AddExtendedX vg9:d vg3:u vg6:u #2
LdrW vg10:d [vg9,-,s1,x0,f0,c-,8]
Return vg10:u #0 #0 #0
)text" },
    { "checked arrays",
      R"text(Entry #1 #2 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrW vg6:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg7:d [vg4,-,s1,x0,f0,c-,16]
UbfmX vg8:d vg1:u #32 #63
SubW vg9:d vg8:u vg6:u
AddImmediateX vg10:d vg9:u #16 #0
SubsX pg32:d vg10:u vg7:u
TrapIf #8 #28
AddExtendedX vg11:d vg5:u vg8:u #2
LdrW vg12:d [vg11,-,s1,x0,f0,c-,8]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
OrrW vg13:d pg32:u vg3:u
AddShiftedX vg14:d vg9:u vg13:u #0 #0
AddImmediateX vg15:d vg14:u #17 #0
SubsX pg32:d vg15:u vg7:u
TrapIf #8 #28
AddShiftedX vg16:d vg5:u vg13:u #0 #0
AddExtendedX vg17:d vg16:u vg8:u #2
LdurB vg18:d [vg17,-,s1,x0,f0,c-,16]
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
UbfmX vg19:d vg2:u #32 #63
SubW vg20:d vg19:u vg6:u
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg7:u
TrapIf #8 #28
AddExtendedX vg22:d vg5:u vg19:u #2
LdrW vg23:d [vg22,-,s1,x0,f0,c-,8]
SubsW pg32:d vg3:u vg23:u
TrapIf #2 #23
OrrW vg24:d pg32:u vg3:u
AddShiftedX vg25:d vg20:u vg24:u #0 #0
AddImmediateX vg26:d vg25:u #17 #0
SubsX pg32:d vg26:u vg7:u
TrapIf #8 #28
AddShiftedX vg27:d vg5:u vg24:u #0 #0
AddExtendedX vg28:d vg27:u vg19:u #2
LdursbW vg29:d [vg28,-,s1,x0,f0,c-,16]
AddW vg30:d vg18:u vg29:u
Return vg30:u #0 #0 #0
)text" },
