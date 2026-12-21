// SPDX-License-Identifier: Apache-2.0
// A directory of the grant swapped with a link to outside while the guest opens through it (P14a Task 16,
// review focus 1): no open ever reads a byte of `outside/secret`. The swap is this OS's row
// (testing/SwapRows).

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>

#include <isoline/testing/JoiningThread.hpp>
#include <isoline/wasi/testing/NativeDescriptorWorld.hpp>
#include <isoline/wasi/testing/SwapRows.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::flagsOf;
using isoline::wasi::testing::NativeDescriptorWorld;
namespace types = filesystem::types;

namespace
{

/// How long the guest side opens while the other thread swaps.
constexpr auto StressDuration = std::chrono::seconds { 5 };

/// Whether directory links can be made under @p directory (Windows without the privilege cannot).
[[nodiscard]] bool canLink(std::filesystem::path const& directory)
{
    auto error = std::error_code {};
    std::filesystem::create_directory_symlink("missing", directory / "probe-link", error);
    if (error)
        return false;
    std::filesystem::remove(directory / "probe-link", error);
    return true;
}

} // namespace

TEST_CASE("SwapStress.renameRace", "[threading]")
{
    auto world = NativeDescriptorWorld {};
    auto const granted = world.granted();
    if (!canLink(granted))
        SKIP("symbolic links cannot be made here (SeCreateSymbolicLinkPrivilege)");
    std::filesystem::create_directories(granted / "d");
    NativeDescriptorWorld::writeFile(granted / "d" / "secret", "inside");
    std::filesystem::create_directory_symlink("../outside", granted / "link");
    auto const grant = world.grant();
    auto const& row = isoline::wasi::testing::swapRow();
    auto stop = std::atomic<bool> { false };
    auto swaps = std::atomic<std::size_t> { 0 };
    auto swapper = isoline::testing::JoiningThread { [&] {
        while (!stop.load(std::memory_order_relaxed))
            if (row.exchange(granted / "d", granted / "link"))
                swaps.fetch_add(1, std::memory_order_relaxed);
    } };
    auto opens = std::size_t { 0 };
    auto attempts = std::size_t { 0 };
    auto leaked = std::size_t { 0 };
    auto const deadline = std::chrono::steady_clock::now() + StressDuration;
    while (std::chrono::steady_clock::now() < deadline)
    {
        ++attempts;
        auto opened = world.drive(
            world.host(grant).openAt(world.call(),
                                     flagsOf<types::PathFlags>(types::PathFlags::SymlinkFollow),
                                     "d/secret",
                                     flagsOf<types::OpenFlags>(0),
                                     flagsOf<types::DescriptorFlags>(types::DescriptorFlags::Read)));
        if (!opened)
            continue;
        ++opens;
        auto const chunk = world.run(world.host(*opened).share()->read(16, 0));
        if (chunk
            && std::string(reinterpret_cast<char const*>(chunk->bytes.data()), chunk->bytes.size())
                   == isoline::wasi::testing::OutsideSecret)
            ++leaked;
        // Closed at once: Windows renames no directory with a handle open beneath it, so a file held open
        // would pin `d` in place and no swap would ever land.
        world.drop(*opened);
    }
    stop.store(true, std::memory_order_relaxed);
    swapper.join();
    INFO(std::format("{}: {} swaps, {} opens of {} attempts", row.name, swaps.load(), opens, attempts));
    CHECK(leaked == 0);
    CHECK(swaps.load() > 0);
    CHECK(opens > 0);
}
