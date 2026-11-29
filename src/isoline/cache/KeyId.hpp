// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>

namespace isoline::cache
{

/// Names the key an object was sealed with, without revealing it: the first 8 bytes of an HMAC under
/// the key (D5). Two key holders sharing one cache directory tell their entries apart by it.
using KeyId = std::array<std::byte, 8>;

} // namespace isoline::cache
