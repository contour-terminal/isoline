// SPDX-License-Identifier: Apache-2.0
//
// The AOT cache through the C API (plan P17a, D10): a miss compiles once and stores, a hit loads without
// compiling, an entry tampered with is a miss that is removed, a key others may read is refused, a directory
// of any UTF-8 name works, an older statistics struct gets the prefix it knows, the cache creates no thread,
// and eight threads share one cache. A serialized module's bytes reach no load before they verify.
//
// C++ (isoline_c_test), not C: the cases set up and tamper with directories and files (std::filesystem),
// and two probe the C layer's own seams (detail::loadCached(), detail::deserializeModule()).
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <isoline/c/detail/Cache.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/isoline.h>
#include <isoline/testing/JoiningThread.hpp>

#ifdef __APPLE__
    #include <mach/mach.h>
#elifdef _WIN32
    #include <windows.h>
    // after windows.h
    #include <tlhelp32.h>
#endif

namespace detail = isoline::c::detail;

namespace
{

/* (module (func (export "f") (result i32) i32.const 42)) */
constexpr auto AnswerModule = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f, 0x03, 0x02,
    0x01, 0x00, 0x07, 0x05, 0x01, 0x01, 0x66, 0x00, 0x00, 0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x2a, 0x0b,
});

/// A directory of the case's own beneath the system's temporary directory, removed with everything in it.
class ScratchDirectory
{
  public:
    /// @param name The last component's prefix, UTF-8.
    explicit ScratchDirectory(std::string const& name): _path { makePath(name) }
    {
        std::filesystem::create_directories(_path);
    }
    ScratchDirectory(ScratchDirectory const&) = delete;
    ScratchDirectory(ScratchDirectory&&) = delete;
    ScratchDirectory& operator=(ScratchDirectory const&) = delete;
    ScratchDirectory& operator=(ScratchDirectory&&) = delete;
    ~ScratchDirectory()
    {
        auto error = std::error_code {};
        std::filesystem::remove_all(_path, error);
    }

    /// The directory.
    [[nodiscard]] auto path() const -> std::filesystem::path const& { return _path; }

    /// The cache directory beneath it, as UTF-8.
    [[nodiscard]] auto cacheDirectory() const -> std::string
    {
        auto const text = (_path / "cache").u8string();
        return { text.begin(), text.end() };
    }

  private:
    [[nodiscard]] static auto makePath(std::string const& name) -> std::filesystem::path
    {
        auto random = std::random_device {};
        auto const suffix = std::to_string(random()) + std::to_string(random());
        auto const utf8 =
            std::u8string { name.begin(), name.end() } + std::u8string { suffix.begin(), suffix.end() };
        return std::filesystem::temp_directory_path() / std::filesystem::path { utf8 };
    }

    std::filesystem::path _path;
};

/// Deletes an error when it goes out of scope.
struct ErrorGuard
{
    isoline_error_t* error = nullptr;
    /// @param owned The error, whose ownership passes to the guard.
    explicit ErrorGuard(isoline_error_t* owned) noexcept: error { owned } {}
    ErrorGuard(ErrorGuard const&) = delete;
    ErrorGuard(ErrorGuard&&) = delete;
    ErrorGuard& operator=(ErrorGuard const&) = delete;
    ErrorGuard& operator=(ErrorGuard&&) = delete;
    ~ErrorGuard() { isoline_error_delete(error); }
};

/// The code of @p error, which it deletes; 0 for none.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const guard = ErrorGuard { error };
    return error == nullptr ? 0 : isoline_error_code(error);
}

/// Whether the compiled engine runs here: the cache's rows skip otherwise.
auto compiledAvailable() -> bool
{
    return codeOf(isoline_engine_availability(ISOLINE_EXECUTION_ENGINE_COMPILED)) == 0;
}

/// A compiled engine.
auto compiledEngine() -> wasm_engine_t*
{
    auto* options = static_cast<isoline_engine_options_t*>(nullptr);
    REQUIRE(isoline_engine_options_new(&options) == nullptr);
    REQUIRE(isoline_engine_options_set_engine(options, ISOLINE_EXECUTION_ENGINE_COMPILED) == nullptr);
    auto* engine = static_cast<wasm_engine_t*>(nullptr);
    REQUIRE(isoline_engine_new(options, &engine) == nullptr);
    isoline_engine_options_delete(options);
    return engine;
}

/// Opens the cache in @p directory (UTF-8).
auto openCache(std::string const& directory, isoline_cache_t** out) -> isoline_error_t*
{
    auto* options = static_cast<isoline_cache_options_t*>(nullptr);
    REQUIRE(isoline_cache_options_new(directory.data(), directory.size(), &options) == nullptr);
    auto* const error = isoline_cache_open(options, out);
    isoline_cache_options_delete(options);
    return error;
}

/// The statistics of @p cache.
auto statisticsOf(isoline_cache_t const* cache) -> isoline_cache_statistics_t
{
    auto statistics = isoline_cache_statistics_t {};
    statistics.struct_size = sizeof statistics;
    REQUIRE(isoline_cache_statistics(cache, &statistics) == nullptr);
    return statistics;
}

/// What the export "f" of @p module returns in a store of @p engine; -1 when it cannot be called.
auto answerOf(wasm_engine_t* engine, wasm_module_t const* module) -> int32_t
{
    auto answer = int32_t { -1 };
    auto* const store = wasm_store_new(engine);
    auto imports = wasm_extern_vec_t WASM_EMPTY_VEC;
    auto* const instance = wasm_instance_new(store, module, &imports, nullptr);
    if (instance != nullptr)
    {
        auto exports = wasm_extern_vec_t WASM_EMPTY_VEC;
        wasm_instance_exports(instance, &exports);
        auto const* const f = exports.size == 1 ? wasm_extern_as_func(exports.data[0]) : nullptr;
        auto results = std::array<wasm_val_t, 1> {};
        auto arguments = wasm_val_vec_t WASM_EMPTY_VEC;
        auto resultVector = wasm_val_vec_t { .size = results.size(), .data = results.data() };
        if (f != nullptr)
        {
            auto* const trap = wasm_func_call(f, &arguments, &resultVector);
            if (trap == nullptr && results[0].kind == WASM_I32)
                answer = results[0].of.i32;
            wasm_trap_delete(trap);
        }
        wasm_extern_vec_delete(&exports);
        wasm_instance_delete(instance);
    }
    wasm_store_delete(store);
    return answer;
}

/// The entries' files of the cache in @p directory.
auto entriesIn(std::filesystem::path const& directory) -> std::vector<std::filesystem::path>
{
    auto entries = std::vector<std::filesystem::path> {};
    for (auto const& entry:
         std::filesystem::directory_iterator { directory / "cache" / "entries" / "objects" })
        entries.push_back(entry.path());
    return entries;
}

/// The threads of this process.
auto threadCount() -> std::size_t
{
#ifdef __APPLE__
    auto* threads = thread_act_array_t {};
    auto count = mach_msg_type_number_t {};
    REQUIRE(task_threads(mach_task_self(), &threads, &count) == KERN_SUCCESS);
    for (auto const index: std::views::iota(mach_msg_type_number_t { 0 }, count))
        mach_port_deallocate(mach_task_self(), threads[index]);
    vm_deallocate(mach_task_self(),
                  reinterpret_cast<vm_address_t>(threads),
                  static_cast<vm_size_t>(count) * sizeof(thread_act_t));
    return count;
#elifdef _WIN32
    auto* const snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    REQUIRE(snapshot != INVALID_HANDLE_VALUE);
    auto entry = THREADENTRY32 {};
    entry.dwSize = sizeof entry;
    auto count = std::size_t { 0 };
    auto const self = GetCurrentProcessId();
    auto found = Thread32First(snapshot, &entry);
    while (found != FALSE)
    {
        count += entry.th32OwnerProcessID == self ? 1 : 0;
        found = Thread32Next(snapshot, &entry);
    }
    CloseHandle(snapshot);
    return count;
#else
    auto const tasks = std::filesystem::directory_iterator { "/proc/self/task" };
    return static_cast<std::size_t>(
        std::distance(std::filesystem::begin(tasks), std::filesystem::end(tasks)));
#endif
}

} // namespace

namespace
{

/// Queues the awaiting coroutine on @p queue again, and records its frame in @p frame.
struct Requeue
{
    detail::DriveQueue& queue;
    std::coroutine_handle<>& frame;

    // The awaitable's members are named by the language, which calls them by these spellings.
    // NOLINTNEXTLINE(readability-identifier-naming)
    [[nodiscard]] auto await_ready() const noexcept -> bool { return false; }
    // NOLINTNEXTLINE(readability-identifier-naming)
    void await_suspend(std::coroutine_handle<> handle)
    {
        frame = handle;
        queue.submit(handle);
    }
    void await_resume() const noexcept {} // NOLINT(readability-identifier-naming)
};

/// More turns than any drive of these cases allows: the runaway outlasts every bound it meets.
constexpr auto RunawayTurns = 1 << 20;

/// A task that outlasts its drive: each turn counts into @p turns, which its caller lends it, and queues it
/// again, for RunawayTurns turns. Bounded rather than endless, so its end is reachable code.
/// Pointers, not references: a coroutine's frame outlives its call, and its caller keeps each pointee alive.
auto runaway(detail::DriveQueue* queue, int* turns, std::coroutine_handle<>* frame) -> core::async::Task<int>
{
    while (*turns < RunawayTurns)
    {
        ++*turns;
        co_await Requeue { .queue = *queue, .frame = *frame };
    }
    co_return *turns;
}

} // namespace

TEST_CASE("Cache.driveThatGivesUpPoisonsTheCache", "[c-api][cache]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory { "isoline-cache-poison-" };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    auto frame = std::coroutine_handle<> {};
    auto turnsAfterTheDrive = 0;
    {
        auto turns = 0;
        auto const guard = std::scoped_lock { cache->lock };
        auto const result = detail::driveCache(*cache, runaway(&cache->queue, &turns, &frame), 16);
        REQUIRE_FALSE(result);
        CHECK(result.error() == detail::DriveError::Runaway);
        // What the runaway left queued borrows `turns`, which ends here: it is gone from the queue unrun.
        CHECK(cache->queue.empty());
        turnsAfterTheDrive = turns;
    }
    CHECK(turnsAfterTheDrive == 17);
    // Every later operation is refused, and runs nothing of the runaway's.
    auto* const engine = compiledEngine();
    auto* module = static_cast<wasm_module_t*>(nullptr);
    auto* const error =
        isoline_module_new_cached(engine, cache, AnswerModule.data(), AnswerModule.size(), &module);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_CACHE_STORAGE);
    CHECK(module == nullptr);
    isoline_error_delete(error);
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
    // The drive leaked the runaway's frame, as a drive that gives up does; this case frees it.
    frame.destroy();
}

TEST_CASE("Cache.missThenHit", "[c-api][cache]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory { "isoline-cache-" };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    auto* const engine = compiledEngine();
    for (auto const round: std::views::iota(uint64_t { 0 }, uint64_t { 2 }))
    {
        auto* module = static_cast<wasm_module_t*>(nullptr);
        REQUIRE(isoline_module_new_cached(engine, cache, AnswerModule.data(), AnswerModule.size(), &module)
                == nullptr);
        CHECK(answerOf(engine, module) == 42);
        wasm_module_delete(module);
        auto const statistics = statisticsOf(cache);
        CHECK(statistics.misses == 1);
        CHECK(statistics.hits == round);
        CHECK(statistics.store_failures == 0);
    }
    CHECK(entriesIn(scratch.path()).size() == 1);
    // The key lies apart from the entries, owner-only.
    CHECK(std::filesystem::is_regular_file(scratch.path() / "cache" / "key" / "cache.key"));
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
}

TEST_CASE("Cache.missCompilesOnce", "[c-api][cache]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory { "isoline-cache-" };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    auto* const engine = compiledEngine();
    auto compiles = 0;
    auto const counting =
        detail::Precompile { [&](isoline::api::Engine const& compiler,
                                 std::span<std::byte const> bytes,
                                 std::span<isoline::runtime::ContextSlotImport const> contextSlots) {
            ++compiles;
            return compiler.precompileWithProof(bytes, contextSlots);
        } };
    auto const bytes = std::as_bytes(std::span { AnswerModule });
    for (auto const expected: { 1, 1, 1 })
    {
        auto loaded = detail::loadCached(engine->state, *cache, bytes, {}, counting);
        REQUIRE(loaded.has_value());
        CHECK(compiles == expected);
    }
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
}

TEST_CASE("Cache.tamperedEntryIsAMiss", "[c-api][cache]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory { "isoline-cache-" };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    auto* const engine = compiledEngine();
    auto* module = static_cast<wasm_module_t*>(nullptr);
    REQUIRE(isoline_module_new_cached(engine, cache, AnswerModule.data(), AnswerModule.size(), &module)
            == nullptr);
    wasm_module_delete(module);
    auto const entries = entriesIn(scratch.path());
    REQUIRE(entries.size() == 1);
    {
        // One byte of the payload's end, flipped in place: the MAC no longer verifies.
        auto file = std::fstream { entries.front(), std::ios::in | std::ios::out | std::ios::binary };
        file.seekg(-40, std::ios::end);
        auto byte = char {};
        file.get(byte);
        file.seekp(-40, std::ios::end);
        file.put(static_cast<char>(byte ^ 0x10));
    }
    module = nullptr;
    REQUIRE(isoline_module_new_cached(engine, cache, AnswerModule.data(), AnswerModule.size(), &module)
            == nullptr);
    CHECK(answerOf(engine, module) == 42);
    wasm_module_delete(module);
    auto const statistics = statisticsOf(cache);
    CHECK(statistics.hits == 0);
    CHECK(statistics.misses == 2);
    CHECK(statistics.removed_corrupt == 1);
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
}

#ifndef _WIN32
TEST_CASE("Cache.exposedKeyRefused", "[c-api][cache]")
{
    auto const scratch = ScratchDirectory { "isoline-cache-" };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    isoline_cache_delete(cache);
    std::filesystem::permissions(scratch.path() / "cache" / "key" / "cache.key",
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write
                                     | std::filesystem::perms::group_read
                                     | std::filesystem::perms::others_read);
    cache = nullptr;
    auto const guard = ErrorGuard { openCache(scratch.cacheDirectory(), &cache) };
    REQUIRE(guard.error != nullptr);
    CHECK(cache == nullptr);
    CHECK(isoline_error_code(guard.error) == ISOLINE_ERROR_CACHE_KEY);
    // Detail 3: cache::KeyError::Exposed; the cause names the file.
    CHECK(isoline_error_detail(guard.error) == 3);
    auto const* const cause = isoline_error_cause(guard.error);
    REQUIRE(cause != nullptr);
    CHECK(std::string_view { isoline_error_message(cause) }.contains("cache.key"));
}
#endif

TEST_CASE("Cache.nonAsciiDirectory", "[c-api][cache]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory {
        "isoline-cach\xc3\xa9-\xe3\x82\xad\xe3\x83\xa3\xe3\x83\x83\xe3\x82\xb7\xe3\x83\xa5-"
    };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    auto* const engine = compiledEngine();
    auto* module = static_cast<wasm_module_t*>(nullptr);
    REQUIRE(isoline_module_new_cached(engine, cache, AnswerModule.data(), AnswerModule.size(), &module)
            == nullptr);
    wasm_module_delete(module);
    CHECK(entriesIn(scratch.path()).size() == 1);
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
}

TEST_CASE("Cache.directoryRefusals", "[c-api][cache]")
{
    auto* options = static_cast<isoline_cache_options_t*>(nullptr);
    CHECK(codeOf(isoline_cache_options_new("relative/cache", 14, &options))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_cache_options_new("", 0, &options)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_cache_options_new(nullptr, 3, &options)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_cache_options_new("/\xff\xfe", 3, &options)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(options == nullptr);
    CHECK(codeOf(isoline_cache_options_set_max_total_bytes(nullptr, 1)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(codeOf(isoline_cache_open(nullptr, nullptr)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_cache_delete(nullptr);
    isoline_cache_options_delete(nullptr);
}

TEST_CASE("Cache.olderStatisticsStructGetsPrefix", "[c-api][cache]")
{
    auto const scratch = ScratchDirectory { "isoline-cache-" };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    constexpr auto Sentinel = uint64_t { 0xa5a5'a5a5'a5a5'a5a5 };
    auto statistics =
        isoline_cache_statistics_t { .struct_size = offsetof(isoline_cache_statistics_t, evicted),
                                     .hits = Sentinel,
                                     .misses = Sentinel,
                                     .removed_corrupt = Sentinel,
                                     .evicted = Sentinel,
                                     .store_failures = Sentinel };
    REQUIRE(isoline_cache_statistics(cache, &statistics) == nullptr);
    CHECK(statistics.hits == 0);
    CHECK(statistics.misses == 0);
    CHECK(statistics.removed_corrupt == 0);
    CHECK(statistics.evicted == Sentinel);
    CHECK(statistics.store_failures == Sentinel);
    for (auto const size:
         { std::size_t { 0 }, std::size_t { 15 }, std::size_t { 4097 }, std::size_t { 8192 } })
    {
        statistics.struct_size = size;
        CHECK(codeOf(isoline_cache_statistics(cache, &statistics)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    }
    // A larger struct, of a later minor: every byte past this library's fields zeroed, nothing past its size.
    auto larger = std::array<uint64_t, 10> {};
    larger.fill(Sentinel);
    larger[0] = 8 * sizeof(uint64_t);
    REQUIRE(isoline_cache_statistics(cache, reinterpret_cast<isoline_cache_statistics_t*>(larger.data()))
            == nullptr);
    CHECK(larger[6] == 0);
    CHECK(larger[7] == 0);
    CHECK(larger[8] == Sentinel);
    CHECK(codeOf(isoline_cache_statistics(nullptr, &statistics)) == ISOLINE_ERROR_INVALID_ARGUMENT);
    isoline_cache_delete(cache);
}

TEST_CASE("Cache.createsNoThread", "[c-api][cache]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory { "isoline-cache-" };
    auto* const engine = compiledEngine();
    auto const before = threadCount();
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    CHECK(threadCount() == before);
    for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
    {
        auto* module = static_cast<wasm_module_t*>(nullptr);
        REQUIRE(isoline_module_new_cached(engine, cache, AnswerModule.data(), AnswerModule.size(), &module)
                == nullptr);
        CHECK(threadCount() == before);
        wasm_module_delete(module);
    }
    isoline_cache_delete(cache);
    CHECK(threadCount() == before);
    wasm_engine_delete(engine);
}

TEST_CASE("CacheThreads.eightThreadsShareOneCache", "[c-api][cache][threading]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto const scratch = ScratchDirectory { "isoline-cache-" };
    auto* cache = static_cast<isoline_cache_t*>(nullptr);
    REQUIRE(openCache(scratch.cacheDirectory(), &cache) == nullptr);
    auto* const engine = compiledEngine();
    constexpr auto Threads = 8;
    constexpr auto Rounds = 8;
    auto answered = std::atomic<int> { 0 };
    {
        auto threads = std::vector<isoline::testing::JoiningThread> {};
        for ([[maybe_unused]] auto const thread: std::views::iota(0, Threads))
            threads.emplace_back([&] {
                for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
                {
                    auto* module = static_cast<wasm_module_t*>(nullptr);
                    auto* const error = isoline_module_new_cached(
                        engine, cache, AnswerModule.data(), AnswerModule.size(), &module);
                    if (error == nullptr && answerOf(engine, module) == 42)
                        ++answered;
                    isoline_error_delete(error);
                    wasm_module_delete(module);
                }
            });
    }
    CHECK(answered.load() == Threads * Rounds);
    auto const statistics = statisticsOf(cache);
    CHECK(statistics.hits + statistics.misses == uint64_t { Threads } * uint64_t { Rounds });
    // The cache's lock is held around each of its operations, not around a compile: threads that miss at
    // once each compile, and each stores the same entry. After the first store, every lookup hits.
    CHECK(statistics.misses >= 1);
    CHECK(statistics.misses <= uint64_t { Threads });
    CHECK(statistics.store_failures == 0);
    CHECK(entriesIn(scratch.path()).size() == 1);
    wasm_engine_delete(engine);
    isoline_cache_delete(cache);
}

TEST_CASE("Serialize.unverifiedBytesNeverLoad", "[c-api][serialize]")
{
    if (!compiledAvailable())
        SKIP("the compiled engine does not run here");
    auto* const engine = compiledEngine();
    auto* module = static_cast<wasm_module_t*>(nullptr);
    REQUIRE(isoline_module_new(engine, AnswerModule.data(), AnswerModule.size(), &module) == nullptr);
    auto serialized = wasm_byte_vec_t WASM_EMPTY_VEC;
    REQUIRE(isoline_module_serialize(module, &serialized) == nullptr);
    auto loads = 0;
    auto const counting = detail::LoadVerified { [&](isoline::api::Engine const& loader,
                                                     isoline::cache::VerifiedObject const& object) {
        ++loads;
        return loader.loadPrecompiled(object, {});
    } };
    auto bytes =
        std::vector<std::byte> { reinterpret_cast<std::byte const*>(serialized.data),
                                 reinterpret_cast<std::byte const*>(serialized.data) + serialized.size };
    REQUIRE(detail::deserializeModule(engine->state, bytes, counting).has_value());
    CHECK(loads == 1);
    // Tampered, truncated or random: refused before the load.
    bytes[bytes.size() / 2] ^= std::byte { 0x01 };
    auto tampered = detail::deserializeModule(engine->state, bytes, counting);
    REQUIRE_FALSE(tampered.has_value());
    CHECK(codeOf(tampered.error()) == ISOLINE_ERROR_OBJECT_REFUSED);
    auto truncated =
        detail::deserializeModule(engine->state, std::span { bytes }.first(bytes.size() - 1), counting);
    REQUIRE_FALSE(truncated.has_value());
    CHECK(codeOf(truncated.error()) == ISOLINE_ERROR_OBJECT_REFUSED);
    std::ranges::fill(bytes, std::byte { 0x5a });
    auto random = detail::deserializeModule(engine->state, bytes, counting);
    REQUIRE_FALSE(random.has_value());
    CHECK(codeOf(random.error()) == ISOLINE_ERROR_OBJECT_REFUSED);
    CHECK(loads == 1);
    wasm_byte_vec_delete(&serialized);
    wasm_module_delete(module);
    wasm_engine_delete(engine);
}
