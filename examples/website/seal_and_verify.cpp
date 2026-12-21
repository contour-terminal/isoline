// SPDX-License-Identifier: Apache-2.0
//
// An object, from seal to run (website/cache/embedding.md): the key holder compiles a guest and seals the
// code under its key; the object's bytes leave the process, as an .isoline file or a cache entry does; what
// comes back runs only once its MAC verifies under the same key. The storage here is a vector.

#include <cstddef>
#include <cstdlib>
#include <print>
#include <utility>
#include <vector>

#include "Objects.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/cache/Envelope.hpp>

namespace cache = isoline::cache;

int main()
{
    auto const engine = isoline::api::Engine { website::compiledEngine() };
    auto const wasm = website::sevenGuest();
    auto const key = website::keyOf(std::byte { 0x5a });
    auto bytes = website::seal(engine, key, wasm);

    // --8<-- [start:verify]
    // Bytes from a file are attacker-controlled: the size, the magic, the version, the key id and then the
    // MAC are checked, and nothing of variable length is read before the MAC verifies.
    auto verified = cache::verifyObject(key, std::move(bytes), cache::ObjectLimits {});
    if (!verified)
        website::fail("refused");
    // --8<-- [end:verify]
    std::println("verified");
    return website::runSeven(engine, *verified);
}
