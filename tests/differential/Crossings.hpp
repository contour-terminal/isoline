// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <span>

#include "Observation.hpp"
#include <isoline/binary/Opcode.hpp>

namespace isoline::differential
{

/// The calls that crossed from one instance of a run's linked modules into another while the run executed,
/// counted: what a test asserts its pairs do, rather than infer it from their code.
struct Crossings
{
    /// The crossings by each call instruction that made one: call, call_indirect, call_ref and their tail
    /// forms.
    std::map<binary::Opcode, uint64_t> calls;
    /// Those into an instance that waits further down: the consumer called back from the provider it called.
    uint64_t back = 0;
    /// Those of back made while an invocation a host function nested runs (RecordingHost's re-entries).
    uint64_t backWithinReentry = 0;
};

/// The reference interpreter as one more participant of a run of @p modules, which counts into @p crossings
/// as it runs: it is compared like any other, so the crossings are those of the run that is compared, in
/// every observation mode.
/// @param modules The run's modules, in the order they are instantiated.
/// @param crossings Where the counts go: not null (checked), and not read while a run is in progress.
/// @return The participant, named "reference.crossings".
[[nodiscard]] Participant crossingsParticipant(std::span<LoadedModule const> modules,
                                               std::shared_ptr<Crossings> crossings);

} // namespace isoline::differential
