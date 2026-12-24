// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace isoline::runtime
{

/// A thing the API re-exports; declared first, defined below.
struct Thing;

struct Thing
{
    int value = 0;
};

/// An overload set the API re-exports.
void use(int value);
void use(double value);

/// Internal, and not re-exported.
struct Hidden
{
};

} // namespace isoline::runtime
