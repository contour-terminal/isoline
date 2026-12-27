// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <isoline/json/Limits.hpp>

namespace isoline::dap
{

/// The caps on what a client may cost the server. They guard against a broken client, not a hostile one,
/// which has the rights of whoever started the server anyway.
struct Limits
{
    /// The longest header of a message, in bytes, the empty line that ends it included. Past it the stream is
    /// closed, as nothing tells where the next message begins.
    std::size_t headerBytes = 256;
    std::size_t headerFields = 8; ///< The most fields of a header. Past it the stream is closed.

    /// The largest message, in bytes. Past it the stream is closed.
    std::size_t messageBytes = std::size_t { 4 } << 20U;

    std::size_t jsonDepth = 64;       ///< The deepest nesting of a message; past it the request is refused.
    std::size_t jsonValues = 100'000; ///< The most values of a message; past it the request is refused.

    /// The most requests that wait to be taken. Past it the stream is closed: a client that sends so many
    /// without reading an answer is broken.
    std::size_t requestsWaiting = 256;

    /// The most requests that wait for the guest to be parked; past it the answer is the error `busy`.
    std::size_t waitingForPark = 64;

    /// The output of the guest that waits to be sent, in bytes, from which on its writes wait.
    std::size_t outputWaiting = std::size_t { 1 } << 20U;
    std::size_t outputEventBytes =
        std::size_t { 64 } << 10U; ///< The most output in one event; more is split.

    std::size_t breakpointsOfRequest =
        4'096;                             ///< The breakpoints one request may set; the rest are unverified.
    std::size_t breakpoints = 65'536;      ///< The breakpoints of a session; the rest are unverified.
    std::size_t variablesOfAnswer = 1'000; ///< The variables one answer gives; more are asked for.
    /// The bytes of names, types and texts from which on an answer gives no more variables.
    std::size_t variableBytesOfAnswer = std::size_t { 1 } << 20U;
    std::size_t variablesOfPage = 100;  ///< Those it gives a client that does not say how many it wants.
    std::size_t framesOfAnswer = 1'000; ///< The frames one answer gives; more are asked for.
    std::size_t nameBytes = 256;        ///< The most that is shown of a name.
    std::size_t typeBytes = 1'024;      ///< The most that is shown of a type, which has templates' arguments.
    std::size_t evaluateNameBytes = 1'024; ///< The longest expression that is given for a variable.
    std::size_t namedChildren = 100;       ///< The children of a value that expressions are given for, and
    std::size_t namedElements = 1'000;     ///< those of them that are called by their numbers.
    std::size_t memoryBytesOfAnswer = std::size_t { 1 } << 20U; ///< The most bytes `readMemory` may ask for.
    std::size_t instructionsOfAnswer = 10'000; ///< The most instructions `disassemble` may ask for.
    std::size_t instructionBytes = 1'000;      ///< The longest text of one of them, such as a br_table's.
    std::size_t sourcesOfAnswer = 10'000; ///< The files `loadedSources` gives; the console tells of more.
    std::size_t resultsOfStop = 10'000;   ///< The expressions whose results the client may open at a stop.
    std::size_t referencesOfStop = 1'000'000; ///< The live references of one stop.

    /// The references of a session, which are never used again; past it values show without children.
    std::size_t references = std::numeric_limits<int32_t>::max();
    std::size_t stepTurns = 10'000; ///< How often one step may go on; past it the stop is shown.

    /// How long a person waits for a `pause` before the console says why it may take its time.
    std::chrono::milliseconds pauseNotice { 1'000 };

    /// How long the requests before a `disconnect`, a `terminate` or the stream's end may still be answered
    /// in full. Behind that a long answer is given up.
    std::chrono::milliseconds answeringAfterEnd { 200 };

    /// How long what is queued may still be written once the client sends no more, before the stream is
    /// closed. A client may send `disconnect` and hang up at once, and read the answer all the same.
    std::chrono::milliseconds writingAfterEnd { 2'000 };
};

/// What reading a message's JSON may cost.
/// @param limits The server's limits.
/// @return Those of them that JSON knows.
[[nodiscard]] constexpr json::Limits jsonLimits(Limits const& limits) noexcept
{
    return { .maxDepth = limits.jsonDepth, .maxBytes = limits.messageBytes, .maxValues = limits.jsonValues };
}

} // namespace isoline::dap
