// SPDX-License-Identifier: Apache-2.0
#pragma once
// WASI 0.2.9's wasi:io (D13's exception, docs/conformance.md): error, poll and streams, served from the 0.3
// host. Its streams are a context's standard streams only (wasi:cli/std*@0.2.9): an output-stream queues on
// the context's OrderedOutput, which wasi:cli/stdout@0.3.3's pumps share; an input-stream reads its
// StandardInputReader, over the claim and remainder wasi:cli/stdin@0.3.3's streams use. What waits (poll,
// block, the blocking-* methods) is a task over a synchronous type: the guest's thread waits, not the store.

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/NetError.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include <isoline/wasi/StandardStreams.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/clocks/HostClocks.hpp>
#include <isoline/wasi/generated/ResourceTypes.hpp>
#include <isoline/wasi/generated/io/error.hpp>
#include <isoline/wasi/generated/io/poll.hpp>
#include <isoline/wasi/generated/io/streams.hpp>

namespace isoline::wasi::compat
{

namespace io = generated::io;

/// What a pollable waits for.
class IReadiness
{
  public:
    virtual ~IReadiness() = default;

    /// Whether it is ready now; never waits.
    [[nodiscard]] virtual bool isReady() const = 0;

    /// Completes once it is ready, or once what it waits on changed. Throws core::async::OperationCancelled
    /// when the awaiting task is stopped first. The caller holds the readiness across the wait.
    [[nodiscard]] virtual core::async::Task<void> becomeReady() = 0;

  protected:
    IReadiness() = default;
    IReadiness(IReadiness const&) = default;
    IReadiness& operator=(IReadiness const&) = default;
    IReadiness(IReadiness&&) = default;
    IReadiness& operator=(IReadiness&&) = default;
};

/// A deadline on the loop's clock (wasi:clocks/monotonic-clock@0.2.9's subscribe-*).
class TimerReadiness final: public IReadiness
{
  public:
    /// @param loop The loop whose clock it reads; outlives the readiness.
    /// @param deadline The mark it is ready at.
    TimerReadiness(core::net::EventLoop& loop, clocks::Mark deadline) noexcept:
        _loop { &loop }, _deadline { deadline }
    {
    }

    [[nodiscard]] bool isReady() const override;
    [[nodiscard]] core::async::Task<void> becomeReady() override;

  private:
    core::net::EventLoop* _loop;
    clocks::Mark _deadline;
};

/// Room in a context's standard output or error (an output-stream's subscribe).
class OutputReadiness final: public IReadiness
{
  public:
    /// @param output The stream; the readiness holds a share.
    explicit OutputReadiness(std::shared_ptr<OrderedOutput> output) noexcept: _output { std::move(output) } {}

    [[nodiscard]] bool isReady() const override;
    [[nodiscard]] core::async::Task<void> becomeReady() override;

  private:
    std::shared_ptr<OrderedOutput> _output;
};

/// Standard input with something to read, its end, or its failure (an input-stream's subscribe).
class InputReadiness final: public IReadiness
{
  public:
    /// @param reader The context's reader; the readiness holds a share.
    explicit InputReadiness(std::shared_ptr<StandardInputReader> reader) noexcept:
        _reader { std::move(reader) }
    {
    }

    [[nodiscard]] bool isReady() const override;
    [[nodiscard]] core::async::Task<void> becomeReady() override;

  private:
    std::shared_ptr<StandardInputReader> _reader;
};

/// wasi:io/error's error: a failure's description.
class HostError final: public io::error::IError
{
  public:
    /// @param message What to-debug-string returns.
    explicit HostError(std::string message) noexcept: _message { std::move(message) } {}

    [[nodiscard]] typed::HostResult<std::string> toDebugString(typed::HostCall& call) noexcept override;

  private:
    std::string _message;
};

/// wasi:io/poll's pollable over a readiness.
class HostPollable final: public io::poll::IPollable
{
  public:
    /// @param readiness What it waits for.
    explicit HostPollable(std::shared_ptr<IReadiness> readiness) noexcept: _readiness { std::move(readiness) }
    {
    }

    [[nodiscard]] typed::HostResult<bool> ready(typed::HostCall& call) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<void>> block(typed::HostCall call) override;

    /// What it waits for.
    [[nodiscard]] std::shared_ptr<IReadiness> const& readiness() const noexcept { return _readiness; }

  private:
    std::shared_ptr<IReadiness> _readiness;
};

/// wasi:io/poll's poll.
class HostPoll final: public io::poll::IHost
{
  public:
    /// @param types The world's resource types, which outlive the host.
    explicit HostPoll(generated::ResourceTypes const& types) noexcept: _types { &types } {}

    [[nodiscard]] core::async::Task<typed::HostResult<std::vector<uint32_t>>> poll(
        typed::HostCall call, std::vector<typed::Borrow<io::poll::IPollable>> in) override;

  private:
    generated::ResourceTypes const* _types;
};

/// What a stream told its guest of a failure: last-operation-failed once, closed from then on.
enum class StreamReport : uint8_t
{
    Unreported, ///< It reported no failure.
    Reported,   ///< It reported its failure: every operation returns closed.
};

/// What a stream's methods share with the tasks they start: they outlive the stream's object.
struct StreamShares
{
    generated::ResourceTypes const* types = nullptr; ///< The world's resource types.
    core::net::EventLoop* loop = nullptr;            ///< The store's loop (Task 17 ruling).
    WasiLimits limits {};                            ///< The caps.
    std::shared_ptr<StreamReport> report = std::make_shared<StreamReport>(StreamReport::Unreported);
};

/// The stream-error result of a stream's method.
template <typename T>
using StreamResult = std::expected<T, io::streams::StreamError>;

/// An output-stream over a context's standard output or error.
class HostOutputStream final: public io::streams::IOutputStream
{
  public:
    /// @param output The context's stream; the object holds a share.
    /// @param shares The types, loop and caps.
    HostOutputStream(std::shared_ptr<OrderedOutput> output, StreamShares shares) noexcept:
        _output { std::move(output) }, _shares { std::move(shares) }
    {
    }

    [[nodiscard]] typed::HostResult<StreamResult<uint64_t>> checkWrite(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<StreamResult<typed::Unit>> write(
        typed::HostCall& call, std::vector<uint8_t> contents) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<typed::Unit>>> blockingWriteAndFlush(
        typed::HostCall call, std::vector<uint8_t> contents) override;
    [[nodiscard]] typed::HostResult<StreamResult<typed::Unit>> flush(typed::HostCall& call) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<typed::Unit>>> blockingFlush(
        typed::HostCall call) override;
    [[nodiscard]] typed::HostResult<typed::Own<io::poll::IPollable>> subscribe(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<StreamResult<typed::Unit>> writeZeroes(typed::HostCall& call,
                                                                           uint64_t len) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<typed::Unit>>> blockingWriteZeroesAndFlush(
        typed::HostCall call, uint64_t len) override;
    [[nodiscard]] typed::HostResult<StreamResult<uint64_t>> splice(
        typed::HostCall& call, typed::Borrow<io::streams::IInputStream> src, uint64_t len) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<uint64_t>>> blockingSplice(
        typed::HostCall call, typed::Borrow<io::streams::IInputStream> src, uint64_t len) override;

  private:
    /// Queues @p bytes within check-write's permit (IoContractBroken past it).
    [[nodiscard]] typed::HostResult<StreamResult<typed::Unit>> queue(typed::HostCall& call,
                                                                     std::vector<std::byte> bytes) noexcept;

    std::shared_ptr<OrderedOutput> _output;
    StreamShares _shares;
};

/// An input-stream over a context's standard input.
class HostInputStream final: public io::streams::IInputStream
{
  public:
    /// @param reader The context's reader; the object holds a share.
    /// @param shares The types, loop and caps.
    HostInputStream(std::shared_ptr<StandardInputReader> reader, StreamShares shares) noexcept:
        _reader { std::move(reader) }, _shares { std::move(shares) }
    {
    }

    [[nodiscard]] typed::HostResult<StreamResult<std::vector<uint8_t>>> read(typed::HostCall& call,
                                                                             uint64_t len) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<std::vector<uint8_t>>>> blockingRead(
        typed::HostCall call, uint64_t len) override;
    [[nodiscard]] typed::HostResult<StreamResult<uint64_t>> skip(typed::HostCall& call,
                                                                 uint64_t len) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<uint64_t>>> blockingSkip(
        typed::HostCall call, uint64_t len) override;
    [[nodiscard]] typed::HostResult<typed::Own<io::poll::IPollable>> subscribe(
        typed::HostCall& call) noexcept override;

  private:
    std::shared_ptr<StandardInputReader> _reader;
    StreamShares _shares;
};

/// A pollable for @p readiness, adopted for the guest.
[[nodiscard]] typed::HostResult<typed::Own<io::poll::IPollable>> adoptPollable(
    typed::HostCall& call,
    generated::ResourceTypes const& types,
    std::shared_ptr<IReadiness> readiness) noexcept;

} // namespace isoline::wasi::compat
