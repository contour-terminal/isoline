// SPDX-License-Identifier: Apache-2.0
// libFuzzer's custom-mutator hook for isoline_object_fuzzer: a mode-1 input keeps its envelope and its MAC
// while its payload is mutated (mutateObjectInput()), so most mutants reach the payload decode and the
// structure check instead of dying as no object.
#include <cstddef>
#include <cstdint>

#include "ObjectFuzzTargets.hpp"

extern "C" std::size_t LLVMFuzzerMutate(uint8_t* data, std::size_t size, std::size_t maxSize);
extern "C" std::size_t LLVMFuzzerCustomMutator(uint8_t* data,
                                               std::size_t size,
                                               std::size_t maxSize,
                                               unsigned int seed);

extern "C" std::size_t LLVMFuzzerCustomMutator(uint8_t* data,
                                               std::size_t size,
                                               std::size_t maxSize,
                                               unsigned int seed)
{
    return isoline::fuzz::objects::mutateObjectInput(
        isoline::fuzz::objects::sharedObjectFixture(), data, size, maxSize, seed, &LLVMFuzzerMutate);
}
