// SPDX-License-Identifier: Apache-2.0
// The cache's link probe (P8 rule 0, label lint): a program that references every public function of
// isoline_identity and isoline_cache, linked against isoline_cache alone and statically against core-cpp, so
// that the symbols scripts/check-engine-free.py reads from it are everything the engine-free half can pull
// in. A function free of I/O is called; one that takes a descriptor, a file system or a directory is
// referenced through a volatile pointer, which the linker resolves as it would a call. Tasks 4 to 7 add the
// functions they add to the cache.

#include <core/Random.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/platform/Clock.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/Cache.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/cache/InMemoryCacheStorage.hpp>
#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/KeyError.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/detail/ParseObject.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace cache = isoline::cache;

int main()
{
    // isoline_identity.
    auto const cpuFeatures = isoline::execution::HostCpuFeatureProbe {}.features();
    auto const pageSize = isoline::execution::HostPageSizeProbe {}.pageSize();
    auto const layout =
        isoline::runtime::layoutOf(isoline::api::hostLayoutRow(), uint64_t { 1 } << 20, pageSize);
    auto const identity = isoline::api::identityOf(isoline::api::IdentityInputs {
        .engine = isoline::api::ExecutionEngine::Compiled,
        .features = isoline::api::compiledPart(isoline::FeatureSet::wasm3()),
        .target = isoline::api::hostTarget(cpuFeatures),
        .guardLayout = layout,
    });

    // isoline_cache: keys, the identity's encoding, the build identity, the MAC key.
    auto const encoded = cache::encodeIdentity(identity);
    auto const decoded = cache::decodeIdentity(encoded);
    auto const key = cache::deriveKey(cache::MacKey::generate(core::systemRandom()).id(),
                                      cache::CoreModuleSource { .moduleHash = cache::hashModule(encoded) },
                                      cache::buildIdentity(),
                                      identity);
    auto const parsed = cache::parseCacheKey(cache::toHex(key));
    auto const macKey = cache::MacKey::fromBytes(std::array<std::byte, cache::MacKey::Bytes> {});
    auto const mac = macKey ? macKey->authenticate(encoded) : cache::Digest {};
    auto const keyReason = cache::reasonOf(cache::KeyError::WrongSize);
    auto const storageReason = cache::reasonOf(cache::StorageErrorCode::Io);
    auto const storageError = cache::StorageError {}.describe();
    auto const keyFailure = cache::KeyFailure {}.describe();
    auto const singleName = cache::isSingleName("name", core::fs::nativePathPolicy());

    // The envelope: sealed, verified, accepted over a trusted channel and parsed.
    auto const sealingKey = cache::MacKey::generate(core::systemRandom());
    auto const sealed =
        cache::sealObject(sealingKey,
                          cache::ObjectContents {
                              .source = cache::CoreModuleSource { .moduleHash = cache::hashModule(encoded) },
                              .identity = identity,
                              .moduleBytes = encoded,
                              .payload = {},
                          });
    auto const sealedBytes = std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() };
    auto const verified = cache::verifyObject(sealingKey, sealedBytes, cache::ObjectLimits {});
    auto const accepted = cache::acceptFromTrustedChannel(sealedBytes, cache::ObjectLimits {});
    auto const parsedObject = cache::detail::parseObject(sealed.bytes(), cache::ObjectLimits {});

    // The storages: the in-memory one constructed and its tasks made (they are lazy, so none runs), the
    // directory one and the key custody referenced.
    auto const clock = core::platform::SystemWallClock {};
    auto memory = std::make_unique<cache::InMemoryCacheStorage>(clock);
    [[maybe_unused]] auto const read = memory->read(key, 0);
    auto* volatile openStorage = &cache::DirectoryCacheStorage::open;
    auto* volatile openUserDirectory = &cache::openUserDirectory;
    auto* volatile loadOrCreateKey = &cache::loadOrCreateKey;
    // The cache: its key derived, an object sealed and fitted to its limits, its tasks made (lazy, none
    // runs) and its statistics read.
    auto objectCache = cache::Cache { *memory, cache::MacKey::generate(core::systemRandom()), clock, {} };
    auto const cacheKey =
        objectCache.keyFor(cache::CoreModuleSource { .moduleHash = cache::hashModule(encoded) }, identity);
    auto const cacheSealed = objectCache.seal(cache::ObjectContents {
        .source = cache::CoreModuleSource { .moduleHash = cache::hashModule(encoded) },
        .identity = identity,
        .moduleBytes = encoded,
        .payload = {},
    });
    [[maybe_unused]] auto const lookup = objectCache.lookup(cacheKey);
    [[maybe_unused]] auto const store = objectCache.store(cacheSealed);
    auto const fits = cache::fitsWithin(cacheSealed, cache::ObjectLimits {});
    auto const torn = cache::isTorn(cacheSealed.bytes());
    auto const statistics = objectCache.statistics();

    std::println("{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}",
                 encoded.size(),
                 decoded.has_value(),
                 parsed.has_value(),
                 static_cast<int>(mac[0]),
                 keyReason.size(),
                 storageReason.size(),
                 storageError.size(),
                 keyFailure.size(),
                 singleName,
                 openStorage != nullptr,
                 openUserDirectory != nullptr,
                 loadOrCreateKey != nullptr,
                 verified.has_value(),
                 accepted.has_value(),
                 parsedObject.has_value(),
                 fits,
                 torn,
                 statistics.hits);
    return 0;
}
