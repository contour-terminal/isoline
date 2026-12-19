// SPDX-License-Identifier: Apache-2.0
// Compiled with Isoline's compile options and optimized (CMakeLists.txt): what the float policy makes of a *
// b + c.

#include "FloatContraction.hpp"

namespace isoline::testing
{

double multiplyAddUnderThePolicy(double a, double b, double c) noexcept
{
    return (a * b) + c;
}

} // namespace isoline::testing
