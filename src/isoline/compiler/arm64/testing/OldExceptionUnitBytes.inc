// SPDX-License-Identifier: Apache-2.0
// A throw's exit with the resume sequence after it, and a landing pad's opening (#541's L6), under each hardening with
// short and relaxed branches, as their C++ emitted them before they became steps, printed by
// Arm64Frames.captureOldExceptionBytes at df5f83d3f, since removed: bytes in hex, then frame records.
// clang-format off
    { "exception throw plain short", "010000141f080071c1010054910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad plain short", "bb0b40f9 " },
    { "exception throw plain far", "010000141f080071400000540e000014910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad plain far", "bb0b40f9 " },
    { "exception throw bti short", "010000141f080071c1010054910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad bti short", "9f2403d5bb0b40f9 " },
    { "exception throw bti far", "010000141f080071400000540e000014910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad bti far", "9f2403d5bb0b40f9 " },
    { "exception throw pac short", "010000141f080071c1010054910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad pac short", "bb0b40f9 " },
    { "exception throw pac far", "010000141f080071400000540e000014910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad pac far", "bb0b40f9 " },
    { "exception throw bti+pac short", "010000141f080071c1010054910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad bti+pac short", "9f2403d5bb0b40f9 " },
    { "exception throw bti+pac far", "010000141f080071400000540e000014910341b9300080d21f2503d5b00000379100003430772bd531060051fdffff17907b40f91f0200919d7740f9917f40f920021fd601000014 " },
    { "exception pad bti+pac far", "9f2403d5bb0b40f9 " },
