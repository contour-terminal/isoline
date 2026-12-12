// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/FrameWalker.hpp>

#include <cstdint>
#include <cstring>
#include <optional>

#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

namespace
{
    /// The word of a frame record at @p address: memory generated code wrote, read as it lies.
    [[nodiscard]] std::uintptr_t wordAt(std::uintptr_t address) noexcept
    {
        auto word = std::uintptr_t { 0 };
        std::memcpy(&word, reinterpret_cast<void const*>(address), sizeof(word));
        return word;
    }
} // namespace

FrameWalker::FrameWalker(CompiledCodeIndex const& index, compiler::ExecutionState const& state) noexcept:
    FrameWalker { index,
                  runtime::ExitFrame { .framePointer = state.exitFramePointer,
                                       .returnAddress = state.exitReturnAddress } }
{
}

FrameWalker::FrameWalker(CompiledCodeIndex const& index, runtime::ExitFrame exit) noexcept:
    _index { &index },
    _framePointer { exit.framePointer },
    _returnAddress { strippedReturnAddress(exit.returnAddress) }
{
}

std::optional<WalkedFrame> FrameWalker::next() noexcept
{
    if (_framePointer == 0)
        return std::nullopt;
    auto const code = _index->find(_returnAddress);
    // The chain is generated code's own: every return address on it lies in code the executor runs.
    ISOLINE_INVARIANT(code.has_value() && code->part != CodePart::Other);
    if (code->part == CodePart::EntryAdapter)
    {
        _framePointer = 0;
        return std::nullopt;
    }
    auto const frame =
        WalkedFrame { .framePointer = _framePointer, .returnAddress = _returnAddress, .code = *code };
    _returnAddress = strippedReturnAddress(wordAt(_framePointer + ReturnAddressOffset));
    _framePointer = wordAt(_framePointer + CallerFramePointerOffset);
    return frame;
}

ExitFrameScope::ExitFrameScope(compiler::ExecutionState& state) noexcept:
    _state { &state },
    _savedFramePointer { state.exitFramePointer },
    _savedReturnAddress { state.exitReturnAddress }
{
    state.exitFramePointer = 0;
    state.exitReturnAddress = 0;
}

ExitFrameScope::~ExitFrameScope()
{
    _state->exitFramePointer = _savedFramePointer;
    _state->exitReturnAddress = _savedReturnAddress;
}

} // namespace isoline::execution
