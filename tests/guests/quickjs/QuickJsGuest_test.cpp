// SPDX-License-Identifier: Apache-2.0
//
// The QuickJS conformance guest (docs/javascript-guests.md): QuickJS-ng compiled to a core module whose one
// import is env.print, its scripts run on every engine of the build and their printed lines compared with
// the checked-in expected output. An engine joins by its row in EngineRowTable, a script by its row here.
#include <core/Sha256.hpp>
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "GuestRun.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

using isoline::api::testing::EngineRow;
using isoline::api::testing::engineRows;

namespace
{

/// Which engines a script runs on, by their EngineRow::cost.
enum class ScriptReach : uint8_t
{
    EveryEngine, ///< The oracle too.
    FastEngines, ///< The EngineCost::Fast engines: the oracle takes minutes for it under a sanitizer.
};

/// Whether @p reach takes an engine of @p cost.
bool reaches(ScriptReach reach, isoline::api::testing::EngineCost cost)
{
    return reach == ScriptReach::EveryEngine || cost == isoline::api::testing::EngineCost::Fast;
}

/// A script of the guest: its file name, as the guest's script_name() reports it (its index is its
/// position here, the order build-guest.sh embeds them in), and the engines it runs on.
struct ScriptRow
{
    std::string_view file; ///< The script, e.g. 01-arith.js; its expected output is expected/01-arith.txt.
    ScriptReach reach = ScriptReach::EveryEngine; ///< The engines it runs on.
};

/// Every script of the guest, in its order: scripts/*.js, then the three benchmarks build-guest.sh appends.
constexpr auto ScriptTable = std::to_array<ScriptRow>({
    { .file = "01-arith.js" },
    { .file = "02-closures.js" },
    { .file = "03-gc-cycles.js", .reach = ScriptReach::FastEngines },
    { .file = "03-objects.js" },
    { .file = "04-strings.js" },
    { .file = "05-regex.js" },
    { .file = "06-json.js" },
    { .file = "07-exceptions.js" },
    { .file = "08-test262.js" },
    { .file = "09-splay.js", .reach = ScriptReach::FastEngines },
    { .file = "10-richards.js", .reach = ScriptReach::FastEngines },
    { .file = "11-json-roundtrip.js" },
});

/// The guest's directory in the source tree.
std::filesystem::path guestDirectory()
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "guests" / "quickjs";
}

/// The contents of the file at @p path; empty when it cannot be read.
std::string readText(std::filesystem::path const& path)
{
    auto file = std::ifstream { path, std::ios::binary | std::ios::ate };
    auto const size = file ? static_cast<std::streamoff>(file.tellg()) : std::streamoff { -1 };
    if (size <= 0)
        return {};
    auto text = std::string(static_cast<std::size_t>(size), '\0');
    if (!file.seekg(0).read(text.data(), size))
        return {};
    return text;
}

/// The committed guest's bytes.
std::vector<std::byte> const& guestBytes()
{
    static auto const bytes = [] {
        auto const text = readText(guestDirectory() / "quickjs.wasm");
        auto result = std::vector<std::byte> {};
        result.reserve(text.size());
        for (auto const c: text)
            result.push_back(static_cast<std::byte>(c));
        return result;
    }();
    return bytes;
}

/// The 64-bit FNV-1a hash the guest folds its printed lines into, each followed by a newline, as a
/// non-negative i64 (src/runtime.c).
/// @param text The lines, each ending in '\n'.
/// @return The hash.
uint64_t outputHash(std::string_view text)
{
    auto hash = uint64_t { 0xcbf29ce484222325ULL };
    for (auto const c: text)
        hash = (hash ^ static_cast<uint8_t>(c)) * uint64_t { 0x100000001b3ULL };
    return hash & uint64_t { 0x7fffffffffffffffULL };
}

/// What one run() printed and returned.
struct ScriptOutput
{
    std::string text;  ///< Every printed line, each ending in '\n'.
    uint64_t hash = 0; ///< run()'s result, as its bits.
};

/// The guest, instantiated on one engine with an env.print that collects the printed lines.
class GuestInstance
{
  public:
    /// Loads and instantiates the committed guest on @p row's engine.
    /// @param row The engine.
    explicit GuestInstance(EngineRow const& row):
        _engine { configOf(row) }, _store { _engine, _allocator }, _lines { std::make_shared<std::string>() }
    {
        auto const module = _engine.load(guestBytes());
        REQUIRE(module.has_value());
        auto const i32 = isoline::api::ValueType { .kind = isoline::api::ValueKind::I32 };
        auto imports = isoline::api::Imports {};
        imports.define(
            "env",
            "print",
            isoline::api::FuncType { .params = { i32, i32 }, .results = {} },
            isoline::api::makeHostFunction([lines = _lines](isoline::api::HostContext& context,
                                                            std::span<isoline::api::Value const> values,
                                                            std::span<isoline::api::Value>) noexcept
                                               -> std::expected<void, isoline::api::Abrupt> {
                auto const memory = context.callerMemory(0);
                auto const offset = std::get<isoline::api::I32>(values[0]).bits;
                auto const length = std::get<isoline::api::I32>(values[1]).bits;
                if (memory && uint64_t { offset } + length <= memory->size())
                {
                    for (auto const byte: memory->subspan(offset, length))
                        lines->push_back(static_cast<char>(byte));
                }
                lines->push_back('\n');
                return {};
            }));
        auto instance = _store.instantiate(*module, imports);
        REQUIRE(instance.has_value());
        _instance.emplace(std::move(*instance));
    }

    /// The number of scripts the guest embeds: script_count().
    /// @return Its result.
    uint32_t scriptCount()
    {
        return static_cast<uint32_t>(call("script_count", {}, isoline::api::ValueKind::I32));
    }

    /// The file name of script @p index: script_name(), read from the guest's memory.
    /// @param index The script's index.
    /// @return Its name.
    std::string scriptName(int32_t index)
    {
        return stringAt(call("script_name", argumentsOf(index), isoline::api::ValueKind::I32));
    }

    /// Runs script @p index: run().
    /// @param index The script's index.
    /// @return What it printed and run()'s result.
    ScriptOutput run(int32_t index)
    {
        _lines->clear();
        auto const hash = call("run", argumentsOf(index), isoline::api::ValueKind::I64);
        return ScriptOutput { .text = *_lines, .hash = hash };
    }

  private:
    /// The one i32 argument @p value.
    static std::array<isoline::api::Value, 1> argumentsOf(int32_t value)
    {
        return { isoline::api::Value { isoline::api::I32 { static_cast<uint32_t>(value) } } };
    }

    /// Calls the export @p name.
    /// @param name The export.
    /// @param arguments Its arguments.
    /// @param result The type of its one result: I32 or I64.
    /// @return The result, as its bits.
    uint64_t call(std::string_view name,
                  std::span<isoline::api::Value const> arguments,
                  isoline::api::ValueKind result)
    {
        auto const function = _instance->function(name);
        REQUIRE(function.has_value());
        auto results = std::array { result == isoline::api::ValueKind::I64
                                        ? isoline::api::Value { isoline::api::I64 {} }
                                        : isoline::api::Value { isoline::api::I32 {} } };
        auto const called = _store.call(*function, arguments, results);
        REQUIRE(called.has_value());
        if (auto const* const i64 = std::get_if<isoline::api::I64>(&results.front()))
            return i64->bits;
        return std::get<isoline::api::I32>(results[0]).bits;
    }

    /// The NUL-terminated string at @p offset of the guest's memory.
    /// @param offset Its first byte.
    /// @return The string, without the NUL.
    std::string stringAt(uint64_t offset)
    {
        auto const memory = _instance->memory("memory");
        REQUIRE(memory.has_value());
        auto const size = _store.memorySize(*memory);
        REQUIRE(size.has_value());
        REQUIRE(offset < size->bytes);
        auto const bytes = _store.memoryRange(*memory, offset, size->bytes - offset);
        REQUIRE(bytes.has_value());
        auto const end = std::ranges::find(*bytes, std::byte { 0 });
        REQUIRE(end != bytes->end());
        auto text = std::string {};
        for (auto const byte: std::span { bytes->begin(), end })
            text.push_back(static_cast<char>(byte));
        return text;
    }

    /// An engine configuration of @p row, with the host CPU's features, which the compiled engine needs.
    static isoline::api::EngineConfig configOf(EngineRow const& row)
    {
        auto config = isoline::api::EngineConfig {};
        config.engine = row.engine;
        config.dispatch = row.dispatch;
        config.features = row.features;
        config.cpuFeatures = isoline::execution::HostCpuFeatureProbe {}.features();
        return config;
    }

    isoline::api::Engine _engine;
    isoline::api::HeapMemoryAllocator _allocator;
    isoline::api::Store _store;
    std::shared_ptr<std::string> _lines;
    std::optional<isoline::api::Instance> _instance;
};

} // namespace

TEST_CASE("QuickJsGuest.lockPinsTheCommittedGuest", "[guest]")
{
    // The committed guest is the one guest.lock pins, built with the features it names.
    auto const rows = isoline::benchmarks::parseGuestLock(readText(guestDirectory() / "guest.lock"));
    REQUIRE(rows.has_value());
    REQUIRE(rows->size() == 1);
    CHECK(rows->front().file == "quickjs.wasm");
    REQUIRE_FALSE(guestBytes().empty());
    CHECK(core::toLowerHexString(core::Sha256::hash(guestBytes())) == rows->front().sha256);
}

TEST_CASE("QuickJsGuest.importsPrintAlone", "[guest]")
{
    // No WASI: the guest's one import is env.print.
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto const module = engine.load(guestBytes());
    REQUIRE(module.has_value());
    auto const imports = module->imports();
    REQUIRE(imports.size() == 1);
    CHECK(imports.front().module == "env");
    CHECK(imports.front().name == "print");
}

TEST_CASE("QuickJsGuest.scriptTableIsTheGuests", "[guest]")
{
    // ScriptTable names the guest's scripts in the guest's order, and each has an expected output.
    auto guest = GuestInstance { engineRows().back() };
    REQUIRE(guest.scriptCount() == ScriptTable.size());
    for (auto const [index, row]: core::views::enumerate(ScriptTable))
    {
        CAPTURE(row.file);
        CHECK(guest.scriptName(static_cast<int32_t>(index)) == row.file);
        CHECK(std::filesystem::is_regular_file(
            guestDirectory() / "expected" / std::filesystem::path { row.file }.replace_extension(".txt")));
    }
    // And every expected output is a row's: CMakeLists.txt registers a CTest entry per expected output, which
    // would select no section, and pass, for a script the table lacks.
    for (auto const& entry: std::filesystem::directory_iterator { guestDirectory() / "expected" })
    {
        auto const script = entry.path().filename().replace_extension(".js").string();
        CAPTURE(script);
        CHECK(std::ranges::find(ScriptTable, std::string_view { script }, &ScriptRow::file)
              != ScriptTable.end());
    }
}

TEST_CASE("QuickJsGuest.printsTheExpectedOutput", "[guest]")
{
    // Every script on every engine it reaches prints the checked-in output, and run() returns the hash of
    // exactly what the host received. A section per script, named by its file, so that CTest runs each as an
    // entry of its own (CMakeLists.txt: -c <script>), side by side under ctest -j.
    for (auto const [index, script]: core::views::enumerate(ScriptTable))
    {
        DYNAMIC_SECTION(script.file)
        {
            auto const expected = readText(guestDirectory() / "expected"
                                           / std::filesystem::path { script.file }.replace_extension(".txt"));
            for (auto const& row: engineRows())
            {
                if (!reaches(script.reach, row.cost))
                    continue;
                CAPTURE(row);
                auto guest = GuestInstance { row };
                auto const output = guest.run(static_cast<int32_t>(index));
                CHECK(output.text == expected);
                CHECK(output.hash == outputHash(output.text));
            }
        }
    }
}
