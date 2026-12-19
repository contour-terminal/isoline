// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/StorageTestSupport.hpp>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <vector>

#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/InMemoryCacheStorage.hpp>

namespace isoline::cache::testing
{

CacheKey keyNumbered(std::uint8_t number) noexcept
{
    auto key = CacheKey {};
    std::ranges::fill(key.value, static_cast<std::byte>(number));
    return key;
}

std::vector<std::byte> contentsOf(std::size_t size, std::uint8_t fill)
{
    return std::vector<std::byte>(size, static_cast<std::byte>(fill));
}

core::fs::FileTime fileTimeAt(std::int64_t seconds) noexcept
{
    return core::fs::FileTime { .seconds = seconds, .nanoseconds = 0 };
}

std::string_view nameOf(StorageKind kind) noexcept
{
    return kind == StorageKind::InMemory ? "in memory" : "directory";
}

std::vector<std::string> StorageFixture::cachePath()
{
    return { CachePath.begin(), CachePath.end() };
}

StorageFixture::StorageFixture(StorageKind kind): _base { _fileSystem.root() }, _storage { makeStorage(kind) }
{
}

std::unique_ptr<ICacheStorage> StorageFixture::makeStorage(StorageKind kind)
{
    if (kind == StorageKind::InMemory)
        return std::make_unique<InMemoryCacheStorage>(_clock);
    auto opened = run(DirectoryCacheStorage::open(*_base, cachePath(), _random, _clock));
    if (!opened)
        throw std::runtime_error { "StorageFixture: the cache directory does not open: "
                                   + opened.error().describe() };
    return std::move(*opened);
}

void StorageFixture::setTime(std::int64_t seconds) noexcept
{
    _clock.setNow(std::chrono::system_clock::time_point { std::chrono::seconds { seconds } });
}

} // namespace isoline::cache::testing
