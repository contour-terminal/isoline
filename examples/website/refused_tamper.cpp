// SPDX-License-Identifier: Apache-2.0
//
// A tampered object is refused (website/cache/embedding.md): one flipped bit anywhere in an object's bytes,
// and its MAC no longer verifies under the key that sealed it, so there is no VerifiedObject to load, and
// nothing runs.

#include <cstddef>
#include <cstdlib>
#include <print>
#include <utility>

#include "Objects.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/ObjectError.hpp>

namespace cache = isoline::cache;

int main()
{
    auto const engine = isoline::api::Engine { website::compiledEngine() };
    auto const wasm = website::sevenGuest();
    auto const key = website::keyOf(std::byte { 0x5a });
    auto bytes = website::seal(engine, key, wasm);

    // --8<-- [start:tamper]
    bytes[bytes.size() / 2] ^= std::byte { 1 }; // a writer of the cache directory, who cannot read the key
    auto const verified = cache::verifyObject(key, std::move(bytes), cache::ObjectLimits {});
    if (verified)
        return website::runSeven(engine, *verified); // not reached: the MAC does not verify
    if (verified.error() == cache::ObjectError::MacMismatch)
        std::println("refused: the MAC does not verify; nothing was loaded");
    // --8<-- [end:tamper]
    return EXIT_SUCCESS;
}
