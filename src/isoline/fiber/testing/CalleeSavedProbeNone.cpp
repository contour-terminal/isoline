// SPDX-License-Identifier: Apache-2.0
// A build without the Switch backend has no fiber to probe: its fiber cases skip before they would call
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
