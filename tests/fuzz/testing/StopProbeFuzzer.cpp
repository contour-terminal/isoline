// SPDX-License-Identifier: Apache-2.0
// isoline_fuzz_stop_probe: a fuzz target for FuzzToolProcess_test.cpp alone, linked with LibFuzzerMain.cpp in
// the clang-fuzz presets. An input that spells a stop signal (SIGINT, SIGTERM) raises it while the input
// runs, then prints StopProbeMarker and returns; every other input does nothing. So a test sees, every time,
// a stop that arrives inside an input: the run must finish the input, then stop with libFuzzer's statistics.
// It borrows the load target's FuzzTools row, as it needs one for its command line and is no tool of its own.
#include <array>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <expected>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

#include "../FuzzerEntry.hpp"

namespace
{

/// The signal each input that names one raises.
struct RaisedSignal
{
    std::string_view name; ///< The input that raises it.
    int signal;            ///< The signal.
};

constexpr auto RaisedSignals = std::to_array<RaisedSignal>({
    { .name = "SIGINT", .signal = SIGINT },
    { .name = "SIGTERM", .signal = SIGTERM },
});

std::expected<void, std::string> initialize(std::span<std::string_view const> /*rowFlags*/)
{
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    auto const text = std::string_view { reinterpret_cast<char const*>(input.data()), input.size() };
    for (auto const& row: RaisedSignals)
        if (text == row.name)
        {
            std::ignore = std::raise(row.signal);
            std::println(stderr, "isoline_fuzz_stop_probe: raised {}; the input ends now", row.name);
        }
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::LoadFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
