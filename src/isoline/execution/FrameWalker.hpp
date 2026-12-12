// SPDX-License-Identifier: Apache-2.0
#pragma once

// The frame walker (P5b D17, D18): the Wasm frames of the innermost invocation of compiled code, the newest
// first, read off the frame-pointer chain from the exit frame generated code recorded before it called the
// runtime (ExecutionState::exitFramePointer and exitReturnAddress). Both targets lay a frame record out
// alike: the caller's frame pointer at [fp], the return address at [fp + 8] (x86-64's `push rbp; mov rbp,
// rsp`, arm64's `stp x29, x30, [sp, #-n]!; mov x29, sp`, on every operating system), so one walk serves both.
// An arm64 return address may be signed (pointer authentication); the walker strips it before it looks it up.

#include <cstdint>
#include <optional>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/runtime/ExecutionContext.hpp>

namespace isoline::execution
{

/// The byte offsets of a frame record from its frame pointer, on every target.
inline constexpr auto CallerFramePointerOffset = std::uintptr_t { 0 }; ///< The caller's frame pointer.
inline constexpr auto ReturnAddressOffset = std::uintptr_t { 8 };      ///< The return address into it.

/// @p address with its pointer authentication code removed: `xpaclri` on an arm64 host built by GCC or Clang
/// (a NOP where the processor has no pointer authentication), the address itself on every other host, whose
/// return addresses carry none. One file per row, chosen by CMake (ReturnAddress*.cpp).
/// @param address A return address read from a frame record.
/// @return The address of the instruction it returns to.
[[nodiscard]] std::uintptr_t strippedReturnAddress(std::uintptr_t address) noexcept;

/// One Wasm frame of the walk: its frame pointer, and the return address of the call it is stopped at.
struct WalkedFrame
{
    std::uintptr_t framePointer = 0;  ///< The frame's frame pointer.
    std::uintptr_t returnAddress = 0; ///< The return address of its call, stripped: a site of its code.
    CodeLookup code {};               ///< Its module's code; part Function.
};

/// Walks the Wasm frames of the innermost invocation, the newest first, from the exit frame @p state records,
/// and ends at the first return address inside an entry adapter: the invocation's first frame. A walk whose
/// exit records no frame (exitFramePointer 0: nothing called the runtime yet in this invocation) has no
/// frame. Any return address in no code of the index, or in neither a function nor an adapter, is an
/// invariant failure: the chain is generated code's own, which the index holds all of.
class FrameWalker
{
  public:
    /// A walk from @p state's exit frame.
    /// @param index Every module's code the executor runs; must outlive the walk.
    /// @param state The execution state; its exit frame is read once, here.
    FrameWalker(CompiledCodeIndex const& index, compiler::ExecutionState const& state) noexcept;

    /// A walk from @p exit: an invocation's exit frame parked while it waits (runtime::ParkedExit).
    /// @param index Every module's code the executor runs; must outlive the walk.
    /// @param exit The exit frame.
    FrameWalker(CompiledCodeIndex const& index, runtime::ExitFrame exit) noexcept;

    /// The next frame.
    /// @return It; none once the walk reached the invocation's entry adapter, or had no frame.
    [[nodiscard]] std::optional<WalkedFrame> next() noexcept;

  private:
    CompiledCodeIndex const* _index;
    std::uintptr_t _framePointer;  ///< The next frame's frame pointer; 0 once the walk ended.
    std::uintptr_t _returnAddress; ///< The next frame's return address, stripped.
};

/// Scopes one invocation's exit frame (P5b D17): saves the one the state records (an outer invocation's, when
/// a host function nested this one), records none for the invocation, and restores the saved one however the
/// invocation ends, so that a walk after a nested invocation returned starts at the outer exit again, and a
/// walk in the nested one never reaches past its own entry adapter into the outer invocation's frames.
class ExitFrameScope
{
  public:
    /// Saves @p state's exit frame and records none.
    /// @param state The execution state; must outlive the scope.
    explicit ExitFrameScope(compiler::ExecutionState& state) noexcept;

    /// Restores the saved exit frame.
    ~ExitFrameScope();

    ExitFrameScope(ExitFrameScope const&) = delete;
    ExitFrameScope(ExitFrameScope&&) = delete;
    ExitFrameScope& operator=(ExitFrameScope const&) = delete;
    ExitFrameScope& operator=(ExitFrameScope&&) = delete;

  private:
    compiler::ExecutionState* _state;
    std::uintptr_t _savedFramePointer;  ///< The outer exitFramePointer.
    std::uintptr_t _savedReturnAddress; ///< The outer exitReturnAddress.
};

} // namespace isoline::execution
