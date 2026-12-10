// SPDX-License-Identifier: Apache-2.0
// The portable row of the return-address strip (FrameWalker.hpp): a host whose return addresses carry no
// pointer authentication code, or whose compiled engine does not run (MSVC on arm64 takes the portable float
// row, so runs no compiled code). CMake compiles it for every target but arm64 built by GCC or Clang.
#include <isoline/execution/FrameWalker.hpp>

namespace isoline::execution
{

std::uintptr_t strippedReturnAddress(std::uintptr_t address) noexcept
{
    return address;
}

} // namespace isoline::execution
