// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <isoline/api/Engine.hpp>
#include <isoline/cache/Envelope.hpp>

// The cache is engine-free, so it cannot include api/Engine.hpp; this is the one binary that links both and
// so the one place that can tie the two limits together.
TEST_CASE("ObjectLimits.maxModuleBytesIsTheEnginesLoadLimit", "[cache][api]")
{
    CHECK(isoline::cache::ObjectLimits {}.maxModuleBytes == isoline::api::LoadLimits {}.maxModuleBytes);
}
