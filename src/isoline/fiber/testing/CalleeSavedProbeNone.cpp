// SPDX-License-Identifier: Apache-2.0
// A build with no probe for its platform (neither the Switch backend's assembly nor, on Windows x64, an MSVC
// front end for the MASM one; CalleeSavedProbeTable's rows): its callee-saved case skips before it would call
// these.
#include <cstdint>
#include <cstdlib>

#include <isoline/fiber/testing/CalleeSavedProbe.hpp>

extern "C"
{
    void isolineProbeCalleeSaved(uint64_t const* /*pattern*/,
                                 uint64_t* /*observed*/,
                                 void (* /*callback*/)(void* context),
                                 void* /*context*/)
    {
        std::abort();
    }

    uint64_t isolineReadShadowStackPointer()
    {
        return 0;
    }
}
