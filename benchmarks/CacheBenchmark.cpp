// SPDX-License-Identifier: Apache-2.0
//
// isoline_cache_benchmark [--samples <count>] [--smoke] [--module <name>=<path>]...
//                         [--load-only <name>=<path>]...
//
// What the ahead-of-time cache costs and saves (docs/cache.md, "Measured"): the throughput of
// cache::hashModule() and cache::verifyObject() at 64 KiB, 1 MiB and 16 MiB, and, for each module named, the
// time from nothing to a module that has made its first call, by a fresh compile (Engine::load()) and from
// the cache (open the key and the cache, lookup(), loadPrecompiled()), as the median and the 90th percentile
// of the samples. `--module` modules are instantiated and their run(i32) -> i64 is called with 0, as
// benchmarks/guests export it; `--load-only` modules end at the loaded module, as a generated module that
// exports thousands of functions and may import or loop has no first call to make. `--smoke` takes three
// samples and leaves the 16 MiB throughput row out: what the perf-labelled CTest entry runs, to prove that
// the benchmark works; the numbers are taken by hand on a quiet machine. The composition root: the only place
// here that reads the clock, the file system and the CPU's features.
#include <core/Environment.hpp>
#include <core/Random.hpp>
#include <core/fs/FsError.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/platform/Clock.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "GuestRun.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/cache/Cache.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/FaultInterception.hpp>

namespace
{

using Milliseconds = std::chrono::duration<double, std::milli>;

/// How the process ends.
enum class ExitStatus : uint8_t
{
    Success = 0,   ///< Every row was measured.
    RunFailed = 1, ///< A module could not be read, compiled, cached or run.
    Usage = 2,     ///< The command line is wrong.
};

/// What a module's measured start ends with.
enum class StartEnd : uint8_t
{
    FirstCall, ///< The module is instantiated and its run(0) called.
    Loaded,    ///< The module is loaded, and nothing more.
};

/// A module to measure.
struct ModuleArgument
{
    std::string name;                   ///< What the rows call it.
    std::filesystem::path path;         ///< Where its bytes are.
    StartEnd end = StartEnd::FirstCall; ///< How far a start goes.
};

/// The command line.
struct Arguments
{
    uint32_t samples = 30; ///< How many starts of each kind are timed.
    uint64_t throughputBudgetBytes =
        uint64_t { 64 } << 20;           ///< The bytes one throughput sample hashes or verifies.
    bool includesLargestSize = true;     ///< Whether the 16 MiB throughput row is measured (smoke: no).
    std::vector<ModuleArgument> modules; ///< The modules, in the order given.
};

/// The sizes the throughput rows are taken at.
inline constexpr auto ThroughputSizes =
    std::array<uint64_t, 3> { uint64_t { 64 } << 10, uint64_t { 1 } << 20, uint64_t { 16 } << 20 };

inline constexpr auto SmokeSamples = uint32_t { 3 };
inline constexpr auto SmokeThroughputBudgetBytes = uint64_t { 4 } << 20;

/// A usage failure's text: what is wrong.
using UsageError = std::string;

/// Splits @p text at its first `=`.
/// @param text A `name=path` operand.
/// @return Its name and path, or none where it holds no `=` or an empty side.
std::optional<std::pair<std::string, std::string>> splitAtEquals(std::string_view text)
{
    auto const equals = text.find('=');
    if (equals == std::string_view::npos || equals == 0 || equals + 1 == text.size())
        return std::nullopt;
    return std::pair { std::string { text.substr(0, equals) }, std::string { text.substr(equals + 1) } };
}

/// Parses the command line.
/// @param arguments The operands after the program's name.
/// @return What it asks for, or what is wrong with it.
std::expected<Arguments, UsageError> parseArguments(std::span<char const* const> arguments)
{
    auto parsed = Arguments {};
    auto smoke = false;
    auto samples = std::optional<uint32_t> {};
    auto index = std::size_t { 0 };
    auto const operandOf = [&](std::string_view option) -> std::expected<std::string_view, UsageError> {
        if (index + 1 >= arguments.size())
            return std::unexpected { std::format("{} needs a value", option) };
        ++index;
        return std::string_view { arguments[index] };
    };
    for (; index < arguments.size(); ++index)
    {
        auto const option = std::string_view { arguments[index] };
        if (option == "--smoke")
        {
            smoke = true;
        }
        else if (option == "--samples")
        {
            auto const text = operandOf(option);
            if (!text)
                return std::unexpected { text.error() };
            auto count = uint32_t { 0 };
            auto const [stop, error] = std::from_chars(text->data(), text->data() + text->size(), count);
            if (error != std::errc {} || stop != text->data() + text->size() || count == 0)
                return std::unexpected { std::format("'{}' is no sample count", *text) };
            samples = count;
        }
        else if (option == "--module" || option == "--load-only")
        {
            auto const text = operandOf(option);
            if (!text)
                return std::unexpected { text.error() };
            auto const named = splitAtEquals(*text);
            if (!named)
                return std::unexpected { std::format("{} wants <name>=<path>, not '{}'", option, *text) };
            parsed.modules.push_back(
                ModuleArgument { .name = named->first,
                                 .path = named->second,
                                 .end = option == "--module" ? StartEnd::FirstCall : StartEnd::Loaded });
        }
        else
        {
            return std::unexpected { std::format("unknown option '{}'", option) };
        }
    }
    if (smoke)
    {
        parsed.samples = SmokeSamples;
        parsed.throughputBudgetBytes = SmokeThroughputBudgetBytes;
        parsed.includesLargestSize = false;
    }
    if (samples)
        parsed.samples = *samples;
    return parsed;
}

/// The median and the 90th percentile of a set of durations.
struct Summary
{
    Milliseconds median {}; ///< The middle sample (the mean of the two middle ones for an even count).
    Milliseconds p90 {};    ///< The sample at the nearest rank of 90 %.
};

/// Summarizes @p samples.
/// @param samples At least one duration.
/// @return Their median and 90th percentile.
Summary summarize(std::vector<Milliseconds> samples)
{
    std::ranges::sort(samples);
    auto const count = samples.size();
    auto const middle = count / 2;
    auto const median = count % 2 == 1 ? samples[middle] : (samples[middle - 1] + samples[middle]) / 2;
    auto const rank = ((count * 9) + 9) / 10; // ceil(0.9 * count), 1-based
    return Summary { .median = median, .p90 = samples[rank - 1] };
}

/// Deterministic bytes: the same on every run, so that two runs hash and verify the same data.
/// @param size How many.
/// @return @p size bytes of a fixed pseudo-random stream.
std::vector<std::byte> patternedBytes(uint64_t size)
{
    auto bytes = std::vector<std::byte>(size);
    auto state = uint64_t { 0x9E3779B97F4A7C15 };
    for (auto& byte: bytes)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        byte = static_cast<std::byte>(state >> 56);
    }
    return bytes;
}

/// Reads a file whole.
/// @param path The file.
/// @return Its bytes, or none where it cannot be read.
std::optional<std::vector<std::byte>> readFile(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    if (!stream)
        return std::nullopt;
    auto const text = std::vector<char>(std::istreambuf_iterator<char> { stream }, {});
    auto const bytes = std::as_bytes(std::span { text });
    return std::vector<std::byte>(bytes.begin(), bytes.end());
}

/// Prints one row of the report.
/// @param row Its text.
void report(std::string_view row)
{
    std::println("{}", row);
}

/// Prints a failure.
/// @param text What failed.
/// @return RunFailed.
ExitStatus failed(std::string_view text)
{
    std::println(stderr, "isoline_cache_benchmark: error: {}", text);
    return ExitStatus::RunFailed;
}

/// The time @p work takes.
/// @param clock The steady clock.
/// @param work What to time.
/// @return The time it took.
template <typename Work>
Milliseconds timed(core::IClock const& clock, Work&& work)
{
    auto const start = clock.now();
    std::forward<Work>(work)();
    return std::chrono::duration_cast<Milliseconds>(clock.now() - start);
}

/// The bytes of a megabyte (10^6), the unit throughput is reported in.
inline constexpr auto BytesPerMegabyte = 1.0e6;

/// A throughput in MB/s.
/// @param bytes How many bytes one sample processed.
/// @param time How long it took.
/// @return The rate.
double megabytesPerSecond(uint64_t bytes, Milliseconds time)
{
    return static_cast<double>(bytes) / BytesPerMegabyte / (time.count() / 1000.0);
}

/// Measures hashModule() and verifyObject() at each size, and prints a row of each.
/// @param arguments The command line.
/// @param clock The steady clock.
/// @param engine The engine whose identity the objects carry.
/// @param key The key the objects are sealed and verified with.
/// @return Success, or RunFailed where an object of its own making does not verify.
ExitStatus measureThroughput(Arguments const& arguments,
                             core::IClock const& clock,
                             isoline::api::Engine const& engine,
                             isoline::cache::MacKey const& key)
{
    report("throughput (MB/s = 10^6 bytes per second), median and p90 of the samples");
    for (auto const size: ThroughputSizes)
    {
        if (size == ThroughputSizes.back() && !arguments.includesLargestSize)
            continue;
        auto const module = patternedBytes(size);
        auto const repetitions = std::max<uint64_t>(1, arguments.throughputBudgetBytes / size);

        auto hashRates = std::vector<Milliseconds> {};
        // Keeps every digest alive, so no hash is dropped as unused; volatile is standard C++, which MSVC
        // compiles (it takes no GNU inline assembly).
        uint8_t volatile digestSink = 0;
        for ([[maybe_unused]] auto const sample: std::views::iota(uint32_t { 0 }, arguments.samples))
        {
            auto const time = timed(clock, [&] {
                for ([[maybe_unused]] auto const repetition: std::views::iota(uint64_t { 0 }, repetitions))
                {
                    auto const digest = isoline::cache::hashModule(module);
                    digestSink = static_cast<uint8_t>(digestSink ^ static_cast<uint8_t>(digest[0]));
                }
            });
            hashRates.push_back(time);
        }
        auto const hashed = summarize(hashRates);

        auto const contents = [&] {
            return isoline::cache::ObjectContents {
                .source =
                    isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(module) },
                .identity = engine.identity(),
                .moduleBytes = module,
                .payload = patternedBytes(4096)
            };
        };
        auto const limits = isoline::cache::ObjectLimits {};
        auto const sealed = isoline::cache::sealObject(key, contents(), limits);
        auto verifyTimes = std::vector<Milliseconds> {};
        for ([[maybe_unused]] auto const sample: std::views::iota(uint32_t { 0 }, arguments.samples))
        {
            // verifyObject() takes its bytes by value: the copies are made before the clock starts.
            auto copies = std::vector<std::vector<std::byte>> {};
            for ([[maybe_unused]] auto const repetition: std::views::iota(uint64_t { 0 }, repetitions))
                copies.emplace_back(sealed.bytes().begin(), sealed.bytes().end());
            auto verifiedAll = true;
            auto const time = timed(clock, [&] {
                for (auto& copy: copies)
                    verifiedAll =
                        isoline::cache::verifyObject(key, std::move(copy), limits).has_value() && verifiedAll;
            });
            if (!verifiedAll)
                return failed("an object this process sealed did not verify");
            verifyTimes.push_back(time);
        }
        auto const verified = summarize(verifyTimes);
        report(std::format(
            "  {:>6} KiB  hashModule {:>9.1f} (p90 {:>9.1f})   verifyObject {:>9.1f} (p90 {:>9.1f})",
            size >> 10,
            megabytesPerSecond(size * repetitions, hashed.median),
            megabytesPerSecond(size * repetitions, hashed.p90),
            megabytesPerSecond(size * repetitions, verified.median),
            megabytesPerSecond(size * repetitions, verified.p90)));
    }
    return ExitStatus::Success;
}

/// A number no other run of the benchmark draws, to name its scratch directory by.
/// @return Eight random bytes, as a number.
uint64_t uniqueNumber()
{
    auto bytes = std::array<std::byte, sizeof(uint64_t)> {};
    core::systemRandom().fill(bytes);
    return std::bit_cast<uint64_t>(bytes);
}

/// The collaborators the cache is opened with: a scratch directory this process creates and removes, the key
/// and the entries below it, on the native file system, as the tool opens its own.
class ScratchEnvironment
{
  public:
    /// Creates the scratch directory.
    ScratchEnvironment():
        _directory { std::filesystem::temp_directory_path()
                     / std::format("isoline-cache-benchmark-{}", uniqueNumber()) },
        _fileSystem { *core::fs::makeNativeDescriptorFileSystem(
            _runtime.home(), _runtime.blocking(), _clock, core::systemRandom()) },
        _faultHandlers { isoline::execution::FaultHandlerConfig {},
                         isoline::platform::systemFaultInterception() }
    {
        auto error = std::error_code {};
        std::filesystem::create_directories(_directory, error);
        std::filesystem::permissions(_directory, std::filesystem::perms::owner_all, error);
    }

    ScratchEnvironment(ScratchEnvironment const&) = delete;
    ScratchEnvironment(ScratchEnvironment&&) = delete;
    ScratchEnvironment& operator=(ScratchEnvironment const&) = delete;
    ScratchEnvironment& operator=(ScratchEnvironment&&) = delete;

    /// Removes the scratch directory.
    ~ScratchEnvironment()
    {
        auto error = std::error_code {};
        std::filesystem::remove_all(_directory, error);
    }

    /// @return The runtime tasks run on.
    [[nodiscard]] isoline::cli::ToolRuntime& runtime() noexcept { return _runtime; }

    /// @return The environment the tool's cache is opened on.
    [[nodiscard]] isoline::cli::ToolEnvironment environment()
    {
        return isoline::cli::ToolEnvironment { .fileSystem = *_fileSystem,
                                               .random = core::systemRandom(),
                                               .clock = _clock,
                                               .cpuProbe = _cpuProbe,
                                               .pageSizeProbe = _pageSizeProbe,
                                               .faultHandlers = _faultHandlers,
                                               .alternateStack = nullptr,
                                               .directories =
                                                   isoline::cli::UserDirectories { .keyBase = _directory,
                                                                                   .keyPath = { "key" },
                                                                                   .cacheBase = _directory,
                                                                                   .cachePath = { "cache" } },
                                               .workingDirectory = _directory };
    }

  private:
    isoline::cli::ToolRuntime _runtime;
    core::platform::SystemWallClock _clock;
    std::filesystem::path _directory;
    std::unique_ptr<core::fs::IDescriptorFileSystem> _fileSystem;
    isoline::execution::HostCpuFeatureProbe _cpuProbe;
    isoline::execution::HostPageSizeProbe _pageSizeProbe;
    isoline::cli::FaultHandlerProvider _faultHandlers;
};

/// Instantiates @p module and calls run(0), as far as @p end asks.
/// @param engine The engine.
/// @param module The loaded module.
/// @param end How far to go.
/// @return The failure, or none.
std::optional<std::string> finishStart(isoline::api::Engine const& engine,
                                       isoline::api::Module const& module,
                                       StartEnd end)
{
    if (end == StartEnd::Loaded)
        return std::nullopt;
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto const instance = store.instantiate(module, isoline::api::Imports {});
    if (!instance)
        return "instantiation failed";
    auto const run = instance->function("run");
    if (!run)
        return "the module exports no run";
    auto const args = std::array { isoline::api::Value { isoline::api::I32 { 0 } } };
    auto results = std::array { isoline::api::Value { isoline::api::I64 {} } };
    if (!store.call(*run, args, results))
        return "run(0) did not return";
    return std::nullopt;
}

/// The stages of a start from the cache, summed over nothing: one start's.
struct WarmStages
{
    Milliseconds opening {}; ///< Opening the key and the cache.
    Milliseconds hashing {}; ///< hashModule() of the input and the cache key, as RunVerb.cpp does per start.
    Milliseconds lookup {};  ///< lookup(): reading the entry and verifying it.
    Milliseconds loading {}; ///< loadPrecompiled().
    Milliseconds first {};   ///< Instantiating and the first call.
};

/// The stages' median across the samples, one by one.
/// @param stages One WarmStages per sample.
/// @return The median of each stage.
WarmStages medianStages(std::span<WarmStages const> stages)
{
    auto const medianOf = [&](Milliseconds WarmStages::* member) {
        auto samples = std::vector<Milliseconds> {};
        for (auto const& stage: stages)
            samples.push_back(stage.*member);
        return summarize(std::move(samples)).median;
    };
    return WarmStages { .opening = medianOf(&WarmStages::opening),
                        .hashing = medianOf(&WarmStages::hashing),
                        .lookup = medianOf(&WarmStages::lookup),
                        .loading = medianOf(&WarmStages::loading),
                        .first = medianOf(&WarmStages::first) };
}

/// Measures one module: a fresh compile, and a start from the cache, and prints their rows.
/// @param arguments The command line.
/// @param clock The steady clock.
/// @param scratch Where the cache lies.
/// @param module The module to measure.
/// @return Success, or RunFailed.
ExitStatus measureModule(Arguments const& arguments,
                         core::IClock const& clock,
                         ScratchEnvironment& scratch,
                         ModuleArgument const& module)
{
    auto const bytes = readFile(module.path);
    if (!bytes)
        return failed(std::format("{}: cannot read {}", module.name, module.path.string()));
    auto const config = isoline::benchmarks::configuredForEngine(
        isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled },
        isoline::api::HostCpuFeatureProbe {}.features());
    auto const engine = isoline::api::Engine { config };
    if (auto const prepared = engine.prepareThread(); !prepared)
        return failed("the thread could not be prepared");

    // A fresh compile: Engine::load() and what follows it.
    auto freshTimes = std::vector<Milliseconds> {};
    auto problem = std::optional<std::string> {};
    for ([[maybe_unused]] auto const sample: std::views::iota(uint32_t { 0 }, arguments.samples))
    {
        freshTimes.push_back(timed(clock, [&] {
            auto const loaded = engine.load(*bytes);
            if (!loaded)
                problem = "Engine::load() refused the module";
            else
                problem = finishStart(engine, *loaded, module.end);
        }));
        if (problem)
            return failed(std::format("{}: {}", module.name, *problem));
    }

    // The entry: compiled, sealed and stored once, as the first run of the tool does.
    auto environment = scratch.environment();
    auto& runtime = scratch.runtime();
    auto const identity = engine.identity();
    auto const source = isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(*bytes) };
    auto objectBytes = std::size_t { 0 };
    {
        auto opened =
            runtime.run(isoline::cli::openToolCache(environment, isoline::cli::ToolCacheOptions {}));
        if (!opened)
            return failed(std::format("the cache: {}", opened.error().detail));
        auto payload = engine.precompile(*bytes);
        if (!payload)
            return failed(std::format("{}: precompile() refused the module", module.name));
        auto contents = isoline::cache::ObjectContents {
            .source = source, .identity = identity, .moduleBytes = *bytes, .payload = std::move(*payload)
        };
        if (!opened->cache->canSeal(contents))
            return failed(std::format("{}: the object is larger than the cache's limits", module.name));
        auto const sealed = opened->cache->seal(std::move(contents));
        objectBytes = sealed.bytes().size();
        auto const stored = runtime.run(opened->cache->store(sealed));
        if (!stored)
            return failed(std::format("{}: not stored: {}", module.name, stored.error().describe()));
    }

    // A start from the cache, as the tool makes one: open, hash the input and derive the key, look up, load,
    // and the first call.
    auto warmTimes = std::vector<Milliseconds> {};
    auto stages = std::vector<WarmStages> {};
    auto entryBytes = std::vector<std::byte> {};
    for ([[maybe_unused]] auto const sample: std::views::iota(uint32_t { 0 }, arguments.samples))
    {
        auto stage = WarmStages {};
        auto const total = timed(clock, [&] {
            auto opened =
                std::optional<std::expected<isoline::cli::ToolCache, isoline::cli::ToolCacheFailure>> {};
            stage.opening = timed(clock, [&] {
                opened =
                    runtime.run(isoline::cli::openToolCache(environment, isoline::cli::ToolCacheOptions {}));
            });
            if (!*opened)
            {
                problem = std::format("the cache: {}", (*opened).error().detail);
                return;
            }
            auto& cache = *(**opened).cache;
            auto found = std::optional<isoline::cache::LookupResult> {};
            // What the tool does on every start before the lookup: hash the input, derive the key.
            auto key = std::optional<isoline::cache::CacheKey> {};
            stage.hashing = timed(clock, [&] {
                // The input's address is read through a volatile pointer, so that an optimizing build
                // (link-time optimization included) cannot hash the unchanged input once and reuse it.
                auto const* const volatile input = bytes->data();
                auto const hashed = isoline::cache::CoreModuleSource {
                    .moduleHash = isoline::cache::hashModule(std::span { input, bytes->size() })
                };
                key = cache.keyFor(hashed, identity);
            });
            stage.lookup = timed(clock, [&] { found = runtime.run(cache.lookup(*key)); });
            auto const* const hit = std::get_if<isoline::cache::VerifiedObject>(&*found);
            if (hit == nullptr)
            {
                problem = "the lookup missed";
                return;
            }
            auto loaded = std::optional<std::expected<isoline::api::Module, isoline::api::LoadError>> {};
            stage.loading = timed(clock, [&] { loaded = engine.loadPrecompiled(*hit, {}); });
            if (!*loaded)
            {
                problem = "loadPrecompiled() refused the entry";
                return;
            }
            stage.first = timed(clock, [&] { problem = finishStart(engine, **loaded, module.end); });
            if (entryBytes.empty())
                entryBytes.assign(hit->bytes().begin(), hit->bytes().end());
        });
        if (problem)
            return failed(std::format("{}: {}", module.name, *problem));
        warmTimes.push_back(total);
        stages.push_back(stage);
    }

    // What verifyObject() alone costs on that entry: the part of the lookup that spec section 14's rule 3
    // pays for, set against the whole of a start from the cache.
    auto verifyTimes = std::vector<Milliseconds> {};
    {
        auto opened =
            runtime.run(isoline::cli::openToolCache(environment, isoline::cli::ToolCacheOptions {}));
        if (!opened)
            return failed(std::format("the cache: {}", opened.error().detail));
        auto const limits = isoline::cache::CacheConfig {}.object;
        for ([[maybe_unused]] auto const sample: std::views::iota(uint32_t { 0 }, arguments.samples))
        {
            auto copy = entryBytes;
            auto verified = false;
            verifyTimes.push_back(timed(clock, [&] {
                verified =
                    isoline::cache::verifyObject(opened->cache->key(), std::move(copy), limits).has_value();
            }));
            if (!verified)
                return failed(std::format("{}: the stored entry did not verify", module.name));
        }
    }

    auto const fresh = summarize(freshTimes);
    auto const warm = summarize(warmTimes);
    auto const verify = summarize(verifyTimes);
    auto const median = medianStages(stages);
    report(std::format("{} ({} bytes of module, {} of object, {} samples, ends at {})",
                       module.name,
                       bytes->size(),
                       objectBytes,
                       arguments.samples,
                       module.end == StartEnd::FirstCall ? "the first call" : "the loaded module"));
    report(std::format("  fresh compile  Engine::load() ... {:>10.3f} ms median  {:>10.3f} ms p90",
                       fresh.median.count(),
                       fresh.p90.count()));
    report(std::format("  from the cache open ... first call {:>10.3f} ms median  {:>10.3f} ms p90",
                       warm.median.count(),
                       warm.p90.count()));
    report(std::format("    stages (medians) open {:.3f}  hash+key {:.3f}  lookup {:.3f}  loadPrecompiled "
                       "{:.3f}  first call {:.3f} ms",
                       median.opening.count(),
                       median.hashing.count(),
                       median.lookup.count(),
                       median.loading.count(),
                       median.first.count()));
    report(std::format("  speed-up (medians) {:.1f}x", fresh.median / warm.median));
    report(std::format("  verifyObject alone {:>10.3f} ms median = {:.2f} % of the start from the cache",
                       verify.median.count(),
                       100.0 * (verify.median / warm.median)));
    return ExitStatus::Success;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const parsed = parseArguments(std::span { argv, static_cast<std::size_t>(argc) }.subspan(1));
    if (!parsed)
    {
        std::println(stderr, "isoline_cache_benchmark: error: {}", parsed.error());
        return static_cast<int>(ExitStatus::Usage);
    }
    auto const clock = core::SteadyClock {};
    auto scratch = ScratchEnvironment {};
    auto environment = scratch.environment();
    auto const config = isoline::benchmarks::configuredForEngine(
        isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled },
        isoline::api::HostCpuFeatureProbe {}.features());
    auto const engine = isoline::api::Engine { config };
    auto opened = scratch.runtime().run(isoline::cli::openToolKey(environment));
    if (!opened)
        return static_cast<int>(failed(std::format("the key: {}", opened.error().detail)));
    if (auto const status = measureThroughput(*parsed, clock, engine, *opened); status != ExitStatus::Success)
        return static_cast<int>(status);
    for (auto const& module: parsed->modules)
        if (auto const status = measureModule(*parsed, clock, scratch, module); status != ExitStatus::Success)
            return static_cast<int>(status);
    return static_cast<int>(ExitStatus::Success);
}
