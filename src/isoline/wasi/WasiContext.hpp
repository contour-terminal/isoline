// SPDX-License-Identifier: Apache-2.0
#pragma once
// The per-store state of the WASI host (P14a D8): the grants, the preopens opened from them, the exit the
// guest asked for and the insecure seed. A component store holds it as its embedder state.

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/HostBytes.hpp>
#include <isoline/wasi/StandardStreams.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>

namespace isoline::wasi
{

/// Why a preopen guard refused a grant (D9).
enum class GrantRefusal : uint8_t
{
    IsKeyDirectory,       ///< The grant is the key directory.
    ContainsKeyDirectory, ///< The key directory lies beneath the grant.
    InsideKeyDirectory,   ///< The grant lies beneath the key directory.
    IdentityUnavailable,  ///< The file system cannot tell (fail closed).
};

/// Decides on an opened preopen before the guest can see it (D9): the descriptor checked is the descriptor
/// kept, so nothing can swap the directory between the check and the open.
class IPreopenGuard
{
  public:
    virtual ~IPreopenGuard() = default;

    /// Whether the guest may have @p opened.
    /// @param opened The preopen as opened; outlives the task.
    /// @return Nothing; or why not.
    [[nodiscard]] virtual core::async::Task<std::expected<void, GrantRefusal>> check(
        core::fs::IDescriptor const* opened) const = 0;

  protected:
    IPreopenGuard() = default;
    IPreopenGuard(IPreopenGuard const&) = default;
    IPreopenGuard& operator=(IPreopenGuard const&) = default;
    IPreopenGuard(IPreopenGuard&&) = default;
    IPreopenGuard& operator=(IPreopenGuard&&) = default;
};

/// Why a WasiContext could not be made. The enumerators are the rows of WasiSetupFailureTable, in order.
enum class WasiSetupFailure : uint8_t
{
    PreopenFailed,         ///< A granted directory did not open.
    GrantRefused,          ///< The preopen guard refused a granted directory.
    TooManyPreopens,       ///< More directories than WasiLimits::maxPreopens.
    ArgumentsTooLarge,     ///< The arguments exceed WasiLimits::maxArgumentBytes.
    EnvironmentTooLarge,   ///< The environment exceeds WasiLimits::maxEnvironmentBytes.
    StandardStreamsFailed, ///< The standard streams could not be made (makeNativeWasiServices()).
    FileSystemFailed,      ///< The native file system could not be made (makeNativeWasiServices()).
};

/// The last WasiSetupFailure enumerator.
inline constexpr auto LastWasiSetupFailure = WasiSetupFailure::FileSystemFailed;

/// One row of WasiSetupFailureTable.
struct WasiSetupFailureRow
{
    WasiSetupFailure failure; ///< The failure; equal to the row's index.
    std::string_view message; ///< What the user is told, before the subject.
};

/// Every WasiSetupFailure, one row each, in enumerator order.
inline constexpr auto WasiSetupFailureTable = std::to_array<WasiSetupFailureRow>({
    { .failure = WasiSetupFailure::PreopenFailed, .message = "cannot open the granted directory" },
    { .failure = WasiSetupFailure::GrantRefused, .message = "refused to grant the directory" },
    { .failure = WasiSetupFailure::TooManyPreopens, .message = "too many granted directories" },
    { .failure = WasiSetupFailure::ArgumentsTooLarge, .message = "the arguments are too large" },
    { .failure = WasiSetupFailure::EnvironmentTooLarge, .message = "the environment is too large" },
    { .failure = WasiSetupFailure::StandardStreamsFailed, .message = "cannot open the standard streams" },
    { .failure = WasiSetupFailure::FileSystemFailed, .message = "cannot make the native file system" },
});
static_assert(meta::firstMisplacedRow<LastWasiSetupFailure>(WasiSetupFailureTable,
                                                            &WasiSetupFailureRow::failure)
                  == meta::NoMisplacedRow,
              "WasiSetupFailureTable must hold one row per WasiSetupFailure, at the index of its enumerator");

/// The message of @p failure's row.
[[nodiscard]] constexpr std::string_view messageOf(WasiSetupFailure failure) noexcept
{
    return WasiSetupFailureTable[static_cast<std::size_t>(failure)].message;
}

/// Why a WasiContext could not be made, and what it names.
struct WasiSetupError
{
    WasiSetupFailure failure = WasiSetupFailure::PreopenFailed; ///< What failed.
    std::string subject;                                        ///< The grant or limit it concerns.
    std::optional<core::fs::FsError> cause {}; ///< The file system's error, for PreopenFailed.
    std::optional<GrantRefusal> refusal {};    ///< The guard's reason, for GrantRefused.
};

/// The exit status the guest asked for (wasi:cli/exit, D10).
struct ExitRequest
{
    uint8_t code = 0; ///< The status.
};

/// One opened preopen (D7, D9): the descriptor is shared, so that a stream reading through it outlives the
/// guest's handle.
struct Preopen
{
    std::shared_ptr<core::fs::IDescriptor> descriptor;  ///< The directory, as opened and checked.
    std::string guestPath;                              ///< What the guest calls it.
    DirectoryAccess access = DirectoryAccess::ReadOnly; ///< What the guest may do there.
};

/// The insecure seed (wasi:random/insecure-seed): drawn once per context.
struct InsecureSeed
{
    uint64_t first = 0;  ///< The tuple's first value.
    uint64_t second = 0; ///< Its second.
};

/// Whether a stream may read standard input now.
enum class StdinClaim : uint8_t
{
    Refused, ///< Another stream reads it.
    Claimed, ///< This one does, until it releases it.
};

/// Standard input as wasi:cli/stdin streams read it (Task 13): one stream at a time, and the bytes a stream
/// read but its guest never took (it dropped the stream), which the next stream gets first. Shared by the
/// context and the stream reading it; any thread.
class StandardInputState
{
  public:
    /// @param maxRemainder The most bytes kept for the next stream (WasiLimits::maxStdinRemainder).
    explicit StandardInputState(std::size_t maxRemainder) noexcept: _maxRemainder { maxRemainder } {}

    /// Claims the input for one stream.
    /// @return Claimed; or Refused while another stream holds it.
    [[nodiscard]] StdinClaim claim() noexcept;

    /// The stream holding the input lets it go.
    void release() noexcept;

    /// Takes at most @p maxBytes of the bytes kept, the oldest first.
    [[nodiscard]] std::vector<std::byte> takeRemainder(std::size_t maxBytes);

    /// Whether bytes are kept.
    [[nodiscard]] bool hasRemainder() const;

    /// Keeps @p bytes, read but not taken, before those kept already; past maxRemainder the newest are lost.
    void giveBack(std::vector<std::byte> bytes);

    /// The most bytes it keeps.
    [[nodiscard]] std::size_t maxRemainder() const noexcept { return _maxRemainder; }

  private:
    mutable std::mutex _mutex;
    std::size_t _maxRemainder;
    std::vector<std::byte> _remainder {};
    bool _isClaimed = false;
};

/// A claim of standard input (StandardInputState::claim()) held by its owner, released when it goes: a claim
/// that nothing took over, as when making the stream that would hold it ran out of memory, is never left
/// standing.
class StandardInputClaim
{
  public:
    /// Claims @p state's input.
    /// @return The claim; or none while another stream holds the input.
    [[nodiscard]] static std::optional<StandardInputClaim> take(std::shared_ptr<StandardInputState> state);

    StandardInputClaim(StandardInputClaim const&) = delete;
    StandardInputClaim& operator=(StandardInputClaim const&) = delete;
    StandardInputClaim(StandardInputClaim&& other) noexcept: _state { std::move(other._state) } {}
    StandardInputClaim& operator=(StandardInputClaim&&) = delete;

    /// Releases the input, unless the claim moved on.
    ~StandardInputClaim();

    /// The state claimed.
    [[nodiscard]] StandardInputState& state() const noexcept { return *_state; }

  private:
    explicit StandardInputClaim(std::shared_ptr<StandardInputState> state) noexcept:
        _state { std::move(state) }
    {
    }

    std::shared_ptr<StandardInputState> _state;
};

/// The WASI state of one component store (D8), its embedder state.
class WasiContext final: public component::api::IEmbedderState
{
  public:
    /// Opens every granted directory once (rights from its DirectoryAccess), passes each opened descriptor to
    /// @p guard and keeps exactly that descriptor; checks the size limits first; draws the insecure seed;
    /// makes the context's standard streams over the services'.
    /// @param services The services; its file system opens the grants. Its loop and standard streams outlive
    ///        the context.
    /// @param grants What the guest is granted.
    /// @param limits The caps.
    /// @param guard Decides on each opened preopen; none when null. Outlives the task.
    /// @return The context; or why not.
    [[nodiscard]] static core::async::Task<std::expected<std::unique_ptr<WasiContext>, WasiSetupError>>
    create(WasiServices services, Grants grants, WasiLimits limits, IPreopenGuard const* guard);

    /// The exit the guest asked for; none until it asks.
    [[nodiscard]] std::optional<ExitRequest> exitRequest() const noexcept { return _exitRequest; }

    /// Records the exit the guest asked for; the first request stands.
    void requestExit(ExitRequest request) noexcept;

    /// What the guest is granted.
    [[nodiscard]] Grants const& grants() const noexcept { return _grants; }

    /// The opened preopens, in the grants' order.
    [[nodiscard]] std::vector<Preopen> const& preopens() const noexcept { return _preopens; }

    /// The caps.
    [[nodiscard]] WasiLimits const& limits() const noexcept { return _limits; }

    /// Standard input's state, which the stream reading it shares.
    [[nodiscard]] std::shared_ptr<StandardInputState> const& standardInput() const noexcept
    {
        return _standardInput;
    }

    /// The insecure seed, drawn when the context was made.
    [[nodiscard]] InsecureSeed insecureSeed() const noexcept { return _insecureSeed; }

    /// Standard output, as every interface that writes it shares it (StandardStreams.hpp).
    [[nodiscard]] std::shared_ptr<OrderedOutput> const& standardOutput() const noexcept
    {
        return _standardOutput;
    }

    /// Standard error, as every interface that writes it shares it.
    [[nodiscard]] std::shared_ptr<OrderedOutput> const& standardError() const noexcept
    {
        return _standardError;
    }

    /// The host bytes this store's wasi:http fields, requests and responses hold, held to
    /// WasiLimits::maxHttpHostBytes; shared with each of them, which may outlive the context.
    [[nodiscard]] std::shared_ptr<HostByteBudget> const& httpBytes() const noexcept { return _httpBytes; }

    /// The host bytes this store's streams hold, held to WasiLimits::maxStreamHostBytes; shared with every
    /// pump (Pump.hpp), which may outlive the context.
    [[nodiscard]] std::shared_ptr<HostByteBudget> const& streamBytes() const noexcept { return _streamBytes; }

    /// The bytes queued on standardOutput() and standardError() and not yet written: a count without a cap,
    /// shared with both, which outlive the context while they write.
    [[nodiscard]] std::shared_ptr<HostByteBudget> const& outputBytes() const noexcept { return _outputBytes; }

    /// Standard input as WASI 0.2.9's input-streams read it, over standardInput()'s state.
    [[nodiscard]] std::shared_ptr<StandardInputReader> const& standardInputReader() const noexcept
    {
        return _standardInputReader;
    }

  private:
    /// Only create() makes a context.
    struct Made
    {
        explicit Made() = default;
    };

  public:
    /// The context of @p grants with its opened @p preopens, its standard streams over @p services'; create()
    /// makes one.
    WasiContext(Made /*made*/,
                WasiServices const& services,
                Grants grants,
                WasiLimits limits,
                std::vector<Preopen> preopens,
                InsecureSeed seed):
        _grants { std::move(grants) },
        _limits { limits },
        _preopens { std::move(preopens) },
        _insecureSeed { seed },
        _standardInput { std::make_shared<StandardInputState>(limits.maxStdinRemainder) },
        _outputBytes { std::make_shared<HostByteBudget>(std::numeric_limits<std::size_t>::max()) },
        _standardOutput { std::make_shared<OrderedOutput>(
            services.loop, services.standardOutput, limits.maxOutputBacklog, _outputBytes) },
        _standardError { std::make_shared<OrderedOutput>(
            services.loop, services.standardError, limits.maxOutputBacklog, _outputBytes) },
        _standardInputReader { std::make_shared<StandardInputReader>(
            services.loop, _standardInput, services.standardInput, limits.maxReadChunk) },
        _httpBytes { std::make_shared<HostByteBudget>(limits.maxHttpHostBytes) },
        _streamBytes { std::make_shared<HostByteBudget>(limits.maxStreamHostBytes) }
    {
    }

  private:
    Grants _grants;
    WasiLimits _limits;
    std::vector<Preopen> _preopens;
    InsecureSeed _insecureSeed;
    std::shared_ptr<StandardInputState> _standardInput;
    std::shared_ptr<HostByteBudget> _outputBytes;
    std::shared_ptr<OrderedOutput> _standardOutput;
    std::shared_ptr<OrderedOutput> _standardError;
    std::shared_ptr<StandardInputReader> _standardInputReader;
    std::shared_ptr<HostByteBudget> _httpBytes;
    std::shared_ptr<HostByteBudget> _streamBytes;
    std::optional<ExitRequest> _exitRequest {};
};

} // namespace isoline::wasi
