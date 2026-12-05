// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// The one key the tests that seal objects across processes share.

#include <isoline/cache/MacKey.hpp>

namespace isoline::cache::testing
{

/// The key `isoline_spec_runner --via-object` and `--write-objects` seal with, and that
/// `isoline_verify_objects` verifies with: fixed, so that two processes seal the same bytes and one verifies
/// what another wrote. It protects nothing; never use it outside tests.
/// @return A key of fixed bytes.
[[nodiscard]] MacKey fixedSealingKey();

} // namespace isoline::cache::testing
