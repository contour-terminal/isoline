// SPDX-License-Identifier: Apache-2.0
// The arm64 row of the return-address strip (FrameWalker.hpp), for GCC and Clang (Apple Clang included);
// CMake compiles it where the float row is arm64's. A frame that signs its return address (paciasp or
// pacibsp, P6's OsHardeningRow) stores lr with a pointer authentication code in its upper bits; xpaclri
// removes a code of either key from lr (HINT #7, so a NOP on a processor without pointer authentication),
// which is why the address goes through x30.
#include <cstdint>

#include <isoline/execution/FrameWalker.hpp>

namespace isoline::execution
{

std::uintptr_t strippedReturnAddress(std::uintptr_t address) noexcept
{
    // xpaclri (HINT #7) strips lr only: the address goes through x30, which the asm declares clobbered.
    auto stripped = address;
    asm("mov x30, %0\n\thint #7\n\tmov %0, x30" : "+r"(stripped) : : "x30");
    return stripped;
}

} // namespace isoline::execution
