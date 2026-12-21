// SPDX-License-Identifier: Apache-2.0
//
// Rotating the key (website/cache/embedding.md): an object sealed under the old key is refused under the new
// one as another key's, before its MAC is even computed, and is made again from the module.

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
    auto const oldKey = website::keyOf(std::byte { 0x5a });
    auto old = website::seal(engine, oldKey, wasm);

    // --8<-- [start:rotate]
    auto const newKey =
        website::keyOf(std::byte { 0xa5 }); // the old one is gone: deleted, or leaked and replaced
    auto const stale = cache::verifyObject(newKey, std::move(old), cache::ObjectLimits {});
    if (!stale && stale.error() == cache::ObjectError::ForeignKey)
        std::println("the old object: made with another key");
    // Made again, from the module, under the new key.
    auto const remade =
        cache::verifyObject(newKey, website::seal(engine, newKey, wasm), cache::ObjectLimits {});
    if (!remade)
        website::fail("refused");
    // --8<-- [end:rotate]
    return website::runSeven(engine, *remade);
}
