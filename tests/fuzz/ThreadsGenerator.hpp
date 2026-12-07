// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ThreadsObservation.hpp>
#include <isoline/Features.hpp>
#include <isoline/binary/Types.hpp>

// The threads generator (P21 D10): modules whose agents, each a store of its own, share one memory and
// race on it through atomics, wait and notify, and grows. ModuleGenerator.hpp's generator builds one store's
// module from the opcode tables; this one builds a program of several agents, whose interesting part is how
// they meet, not which instruction each one runs.
namespace isoline::fuzz
{

/// The features every threads module validates under.
inline constexpr auto ThreadsGeneratorFeatures = FeatureSet::wasm3().with(Feature::Threads);

/// What a threads module is for: which agents run it, and what may depend on their schedule.
enum class ThreadsShape : uint8_t
{
    /// Lane T1: several agents serialized by the interleaving scheduler. Anything goes: plain accesses race,
    /// atomics are mostly aligned, waits have small timeouts on a virtual clock, grows race with accesses to
    /// the pages they add, and every schedule-dependent value may flow anywhere but a wait result, which
    /// reaches its own result only.
    Interleaved,
    /// Lane T2: several agents on real threads. Schedule-independent by construction: plain accesses stay in
    /// each agent's own region, the read-modify-writes are commutative on cells of one operation each, every
    /// wait is a barrier's, with an infinite timeout, and every schedule-dependent value (an RMW's old value,
    /// a wait's result, a notify's count, a grow's result) is dropped.
    RaceFree,
    /// Lane T2s: one agent, unrestricted, on production code with no observer. The module defines its
    /// memory and imports nothing, so Wasmtime's command line runs it too.
    SingleAgent,
    /// Review Focus 1: as Interleaved, weighted to grows and to loops that touch the pages a grow adds, so an
    /// agent is often parked at a schedule point while another grows the memory under it.
    GrowWhileParked,
};

/// The last ThreadsShape enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastThreadsShape = ThreadsShape::GrowWhileParked;

using differential::AgentResult;
using differential::AgentResultCount;
using differential::ThreadsAgentExport;
using differential::ThreadsMaximumPages;
using differential::ThreadsMemoryModule;
using differential::ThreadsMemoryName;

/// A generated threads program: the module every agent instantiates, and how many agents run it.
struct ThreadsModule
{
    ThreadsShape shape = ThreadsShape::Interleaved; ///< Whom it is for.
    uint32_t agents = 1;                            ///< How many agents run it, each with its own index.
    std::string text;             ///< The module in the text format, one instruction a line.
    std::vector<std::byte> bytes; ///< The module, compiled.
    binary::Sharing sharing = binary::Sharing::Shared; ///< Whether its memory is declared shared.
};

/// Builds a threads program of @p shape from the fuzzer's bytes. The same entropy builds the same program;
/// when it runs out, the agent's body ends there. It validates under ThreadsGeneratorFeatures, every loop
/// is bounded and no call recurses, so an agent ends unless a wait outlasts the run; a RaceFree program's
/// barriers end because every agent reaches each of them once, and none of its agents traps.
/// @param entropy The fuzzer's bytes.
/// @param shape Whom the program is for.
/// @return The program.
[[nodiscard]] ThreadsModule generateThreadsModule(std::span<std::byte const> entropy, ThreadsShape shape);

/// The module of @p text compiled by Isoline's text format; it must compile (checked).
/// @param text The module in the text format.
/// @return Its bytes.
[[nodiscard]] std::vector<std::byte> compileThreadsText(std::string_view text);

} // namespace isoline::fuzz
