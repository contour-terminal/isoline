// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::runtime
{

/// A type's identity in its store: equal types, of whichever modules, have one TypeId.
using TypeId = uint32_t;

} // namespace isoline::runtime
