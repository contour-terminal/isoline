// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>

// The debug guests (tests/debug-guests/guests.txt) are what the tests of debug information read and stop in:
// here they run, and check the values their sources state themselves.

namespace api = isoline::api;

namespace
{

/// A row of guests.txt.
struct GuestRow
{
    std::string name;   ///< The module's, without its extension.
    std::string source; ///< The first source file's, which has run().
};

/// The text of the file @p name of the debug guests (REQUIRE: it can be read).
[[nodiscard]] std::string readGuestFile(std::string_view name)
{
    auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "debug-guests" / name;
    INFO(path.string());
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(text.has_value());
    return *text;
}

/// @p text without the blanks around it.
[[nodiscard]] std::string_view trimmed(std::string_view text)
{
    auto const first = text.find_first_not_of(' ');
    if (first == std::string_view::npos)
        return {};
    return text.substr(first, text.find_last_not_of(' ') - first + 1);
}

/// The rows of guests.txt.
[[nodiscard]] std::vector<GuestRow> const& guestRows()
{
    static auto const rows = [] {
        auto parsed = std::vector<GuestRow> {};
        auto const text = readGuestFile("guests.txt");
        for (auto const part: std::views::split(std::string_view { text }, '\n'))
        {
            auto const line = std::string_view { part };
            if (line.empty() || line.starts_with('#'))
                continue;
            auto const nameEnd = line.find('|');
            REQUIRE(nameEnd != std::string_view::npos);
            auto const rest = trimmed(line.substr(nameEnd + 1));
            parsed.push_back(GuestRow { .name = std::string { trimmed(line.substr(0, nameEnd)) },
                                        .source = std::string { rest.substr(0, rest.find_first_of(" |")) } });
        }
        return parsed;
    }();
    return rows;
}

/// What run() returns by the line `// returns: N` of @p source, whose comment may have a third slash.
[[nodiscard]] std::optional<int32_t> statedResult(std::string_view source)
{
    constexpr auto Marker = std::string_view { "// returns: " };
    auto const marker = source.find(Marker);
    if (marker == std::string_view::npos)
        return std::nullopt;
    auto const text = source.substr(marker + Marker.size());
    auto const digits = text.substr(0, text.find('\n'));
    auto result = int32_t { 0 };
    auto const parsed = std::from_chars(digits.data(), digits.data() + digits.size(), result);
    return parsed.ec == std::errc {} ? std::optional { result } : std::nullopt;
}

} // namespace

TEST_CASE("DebugGuests.runReturnsWhatTheSourceStates", "[debug]")
{
    auto const guest = GENERATE(from_range(guestRows()));
    auto const dispatch = GENERATE(from_range(api::availableDispatches()));
    auto const debugCode = GENERATE(api::DebugCode::Omitted, api::DebugCode::Emitted);
    INFO(std::format("{}, dispatch {}, debug code {}",
                     guest.name,
                     static_cast<int>(dispatch),
                     static_cast<int>(debugCode)));

    auto const stated = statedResult(readGuestFile(guest.source));
    REQUIRE(stated.has_value());

    auto const engine = api::Engine { api::EngineConfig { .features = isoline::FeatureSet::wasm3(),
                                                          .engine = api::ExecutionEngine::Interpreter,
                                                          .dispatch = dispatch,
                                                          .debugCode = debugCode } };
    auto const bytes = readGuestFile(guest.name + ".wasm");
    auto const module = engine.load(std::as_bytes(std::span { bytes }));
    INFO((module.has_value() ? std::string {} : api::describe(module.error())));
    REQUIRE(module.has_value());

    auto allocator = api::HeapMemoryAllocator {};
    auto store = api::Store { engine, allocator };
    // No imports: a guest needs none.
    auto const instance = store.instantiate(*module, api::Imports {});
    REQUIRE(instance.has_value());
    if (auto const initialize = instance->typed<void()>("_initialize"))
        REQUIRE(initialize->call(store).has_value());
    auto const run = instance->typed<int32_t()>("run");
    REQUIRE(run.has_value());
    // A negative result is the source's line with the value that is not as stated.
    CHECK(run->call(store) == *stated);
}
