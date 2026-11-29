// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Sha256.hpp>

namespace isoline::cache
{

/// A SHA-256 digest: what the cache names its inputs by (the build, a module, a key).
using Digest = core::Sha256::Digest;

} // namespace isoline::cache
