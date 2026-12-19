// SPDX-License-Identifier: Apache-2.0
// Compiled with contraction allowed and optimized (CMakeLists.txt): the control that shows a fusing compiler
// changes a * b + c's result on this host, so that the policy's TU agreeing with two roundings means
// something.

#include "FloatContraction.hpp"

namespace isoline::testing
{

double multiplyAddContracted(double a, double b, double c) noexcept
{
    return (a * b) + c;
}

} // namespace isoline::testing
