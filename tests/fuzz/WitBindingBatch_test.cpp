// SPDX-License-Identifier: Apache-2.0
// Generator.generatedCodeAlwaysCompiles (P14a Task 20): the bindings the generator makes of every world of
// the first WitBindingBatchFiles fuzz-corpus WIT files that resolve were compiled as one translation unit
// under the project's warnings as errors when this test was built (WriteWitBindingBatch.cpp); it checks that
// the batch holds that many files, so that a corpus that shrank cannot pass with fewer.
#include <catch2/catch_test_macros.hpp>

#include "WitBindingBatch.hpp"

TEST_CASE("Generator.generatedCodeAlwaysCompiles")
{
    CHECK(isoline::fuzz::wit::compiledWitFiles() == ISOLINE_WIT_BINDING_BATCH_FILES);
}
