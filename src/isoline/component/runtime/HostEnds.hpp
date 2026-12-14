// SPDX-License-Identifier: Apache-2.0
#pragma once
// The host's side of a stream or a future (P12 Task 7b, D11): an end that no instance holds and whose copies
// a host producer or consumer serves, through the guest's own pending buffer, on the store's thread.

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>

#include <isoline/api/Extern.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{

class IElementBuffer;

/// What the host answers a copy it serves (D11): Pending carries no result, as Wasmtime 51's Poll::Pending.
enum class HostProgress : uint8_t
{
    Pending,   ///< Not now: the host wakes the end when it can go on (its Waker).
    Completed, ///< It moved what it could; refused when the whole copy moved nothing it asked for (serve()).
    Dropped,   ///< It moved what it could, and the host's side is done: no copy moves an element again.
    Cancelled, ///< It finished a copy it was asked to finish (HostFinish::Yes) early.
};

/// Whether the host is asked to finish a copy now (D11): a guest cancels it.
enum class HostFinish : uint8_t
{
    No,  ///< Move what it can, or answer Pending.
    Yes, ///< Finish now: the guest cancels the copy.
};

/// The host's side of one end (the plan's IHostEndpoint): the producer of a readable end it gave a guest, or
/// the consumer of one a guest gave it. Every call comes on the store's thread.
class IHostEndpoint
{
  public:
    virtual ~IHostEndpoint() = default;

    /// Serves the guest's pending copy through its buffer: elements move only inside this call, so no late
    /// write reaches guest memory. Never re-entered for the same end (HostServe): a wake or a cancel that
    /// comes while it serves, from a call the host makes into the store, is left to this call, and the end
    /// is asked again once it answered Pending. A copy is asked to finish (HostFinish::Yes) once its guest
    /// cancels it: after a Pending answer, or on its first ask when the guest cancels a copy whose serve
    /// EndTable::attachHost() posted for the store's next turn (the host piped a waiting copy's end) before
    /// that turn came.
    /// @param buffer The guest's buffer: an IWritableBuffer when the host writes (a producer), an
    ///        IReadableBuffer when it reads (a consumer). Valid during the call only.
    /// @param finish Whether the guest cancels the copy.
    /// @param waker What wakes the end from any thread once the host can go on after Pending.
    /// @return The host's answer; or its failure, which traps the guest's built-in (HostEndFailed), as do
    ///         Cancelled answered to HostFinish::No and Completed with nothing moved by the whole copy.
    [[nodiscard]] virtual std::expected<HostProgress, isoline::api::HostFailure> serve(
        IElementBuffer& buffer, HostFinish finish, CompletionHandle const& waker) noexcept = 0;

    /// Whether a guest may take the end whose other end this endpoint serves as a stream or a future whose
    /// elements are @p element of @p arena: an end the host made carries no element identity until a guest
    /// takes it (ResourceOperations::lowerEnd()), which adopts the guest's.
    /// @param arena The guest's types.
    /// @param element The elements' type, or none for no payload.
    /// @return Whether the host's elements are of that type.
    [[nodiscard]] virtual bool accepts(types::TypeArena const& arena,
                                       std::optional<types::TypeId> element) const noexcept = 0;

  protected:
    IHostEndpoint() = default;
    IHostEndpoint(IHostEndpoint const&) = default;
    IHostEndpoint& operator=(IHostEndpoint const&) = default;
    IHostEndpoint(IHostEndpoint&&) = default;
    IHostEndpoint& operator=(IHostEndpoint&&) = default;
};

/// Whether a host peer answered Pending and its wake is still to come: what counts it as outstanding to the
/// store's loops (D11's live Wakers).
enum class HostAwait : uint8_t
{
    Idle,     ///< No Pending answer in flight.
    Awaiting, ///< It answered Pending to a copy still pending.
};

/// Whether a host peer is serving its guest end's copy now, and what came for it meanwhile
/// (End::serveHost()). A serve is never re-entered for the same end, as Wasmtime 51 never polls a producer
/// inside its own poll: a wake that comes while it serves is remembered and asks again once it answered
/// Pending, and a cancel of the copy asks the host to finish once it answered (End::cancel()).
enum class HostServe : uint8_t
{
    Idle,    ///< No serve is on the stack.
    Serving, ///< A serve is on the stack.
    Woken,   ///< A serve is on the stack, and the host woke the end meanwhile.
};

/// What an end in the host's place carries: its endpoint and its one preallocated completion record, whose
/// drain serves the guest's pending copy again. Owned by its end; released with it.
class HostPeer
{
  public:
    /// @param endpoint The host's side; not null (checked).
    /// @param record The end's record, open.
    HostPeer(std::shared_ptr<IHostEndpoint> endpoint, CompletionHandle record) noexcept;
    HostPeer(HostPeer const&) = delete;
    HostPeer& operator=(HostPeer const&) = delete;
    HostPeer(HostPeer&&) = delete;
    HostPeer& operator=(HostPeer&&) = delete;
    /// Releases its record: a wake from then on does nothing.
    ~HostPeer();

    /// @return The host's side.
    [[nodiscard]] IHostEndpoint& endpoint() const noexcept { return *_endpoint; }

    /// @return The host's side, shared: what a serve holds alive while it runs.
    [[nodiscard]] std::shared_ptr<IHostEndpoint> const& sharedEndpoint() const noexcept { return _endpoint; }

    /// @return Its record's handle, the Waker's.
    [[nodiscard]] CompletionHandle const& record() const noexcept { return _record; }

    /// @return Whether a wake is awaited.
    [[nodiscard]] HostAwait await() const noexcept { return _await; }

    /// Sets whether a wake is awaited.
    void setAwait(HostAwait await) noexcept { _await = await; }

    /// @return Whether a serve is on the stack.
    [[nodiscard]] HostServe serve() const noexcept { return _serve; }

    /// Sets whether a serve is on the stack.
    void setServe(HostServe serve) noexcept { _serve = serve; }

  private:
    std::shared_ptr<IHostEndpoint> _endpoint;
    CompletionHandle _record;
    HostAwait _await = HostAwait::Idle;
    HostServe _serve = HostServe::Idle;
};

/// The work of a host peer's record: its drain serves the other end's pending copy again (End::wakeHost()).
/// It holds the end's place only, so it may end on any thread, after the store too (ICompletionWork).
/// @param end The host's end, by its place in the store's EndTable.
/// @return It.
/// @throws std::bad_alloc When it cannot be allocated.
[[nodiscard]] std::shared_ptr<ICompletionWork> makeHostWake(canonical::EndValue end);

} // namespace isoline::component::runtime
