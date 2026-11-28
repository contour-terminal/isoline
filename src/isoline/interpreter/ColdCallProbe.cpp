// SPDX-License-Identifier: Apache-2.0

// The cold-call probe (interpreter/CMakeLists.txt): whether ISOLINE_COLD_CALL_ROW, a calling convention under
// which the callee keeps the caller's registers, compiles with the target policy's flags and warnings as
// errors, as leaveTrappedWith() declares and defines it (Context.hpp). Never part of a build.

[[ISOLINE_COLD_CALL_ROW]] int coldCallProbe(int value) noexcept;

[[ISOLINE_COLD_CALL_ROW]] int coldCallProbe(int value) noexcept
{
    return value + 1;
}

int coldCallProbeCaller(int value) noexcept;

int coldCallProbeCaller(int value) noexcept
{
    return coldCallProbe(value);
}
