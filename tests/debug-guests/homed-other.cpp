// SPDX-License-Identifier: Apache-2.0
//
// The second source of the debug guest `homed` (homed.cpp).
#include "homed.hpp"

namespace drawn
{

int Shape::area() const
{
    return sides * weight;
}

int Round::area() const
{
    return radius * radius;
}

Homed::Homed(int first): number { first }, twice { 2 * first }
{
}

template <typename T>
int Crate<T>::sum() const
{
    return static_cast<int>(content) + filled;
}

template struct Crate<long>;

} // namespace drawn

struct Opaque
{
    int secret = 77;
};

Opaque* opaque()
{
    static Opaque only;
    return &only;
}

static void const* volatile kept = nullptr;

void keep(void const* address)
{
    kept = address;
}
