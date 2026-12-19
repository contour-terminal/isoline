// SPDX-License-Identifier: Apache-2.0
//
// The installed cache, isoline::cache, used through its headers (mode include-cache of ConsumerModes.cmake):
// the consumer asks find_package() for component cache alone, as an embedder's process that never runs the
// engine does. Reads the build identity the library was compiled with. Exits 0 if and only if it is not all
// zeros; otherwise it names the check that failed.

#include <cstdio>

#include <isoline/cache/BuildIdentity.hpp>

int main()
{
    if (isoline::cache::buildIdentity().value == isoline::cache::Digest {})
    {
        std::fputs("cache-consumer: check failed: buildIdentity().value != Digest {}\n", stderr);
        return 1;
    }
    return 0;
}
