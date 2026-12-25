// SPDX-License-Identifier: Apache-2.0
//
// async.h: asynchronous host functions from C, over IAsyncHostComponentFunction and IHostCompletion. The
// start callback receives a counted isoline_host_completion_t that any thread settles; the C object keeps the
// flags that turn the C++ completion's checked preconditions (settled once; cancelled only once asked) into
// refusals.
#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/ComponentInterface.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/isoline.h>

namespace componentApi = isoline::component::api;
namespace detail = isoline::c::detail;

namespace isoline::c::detail
{
namespace
{

    /// An isoline_host_completion_t's flags. Each is set once and never cleared.
    constexpr auto SettledFlag = uint8_t { 0b001 }; ///< A settlement was forwarded before any cancel request.
    constexpr auto CancelSeenFlag =
        uint8_t { 0b010 };                           ///< The cancel callback was called: a request was made.
    constexpr auto CallbackFlag = uint8_t { 0b100 }; ///< A cancel callback was registered.

} // namespace
} // namespace isoline::c::detail

/// The host's end of one asynchronous host call (async.h): counted, and weak to its store.
struct isoline_host_completion_t
{
    std::atomic<uint32_t> references { 1 };                         ///< The references held.
    std::shared_ptr<componentApi::IHostCompletion> completion;      ///< The C++ end; ended last.
    std::weak_ptr<isoline::c::detail::ComponentStoreContext> store; ///< The store; expired once it is gone.
    std::atomic<uint8_t> flags { 0 };                               ///< What was claimed (detail::*Flag).
};

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

/// A host failure of the embedder's, of @p code.
auto embedderFailure(uint32_t code) noexcept -> isoline::api::HostFailure
{
    return isoline::api::HostFailure { .kind = isoline::runtime::HostFailureKind::Embedder,
                                       .code = code,
                                       .mismatch = std::nullopt };
}

/// What a settlement of a completion does.
enum class Claim : uint8_t
{
    Nothing, ///< The store is gone: nothing happens.
    Refused, ///< The completion was settled before, and no cancel was asked for.
    Forward, ///< It reaches the C++ completion.
};

/// Claims a settlement of @p completion: refused when it was settled before and no cancellation was asked
/// for, in which case the C++ completion's checked rule of once would end the process.
auto claimSettlement(isoline_host_completion_t& completion) noexcept -> Claim
{
    if (completion.store.expired())
        return Claim::Nothing;
    // After a request, the C++ completion lets the first settlement win and drops the rest.
    if ((completion.flags.load(std::memory_order_acquire) & detail::CancelSeenFlag) != 0)
        return Claim::Forward;
    auto const before = completion.flags.fetch_or(detail::SettledFlag, std::memory_order_acq_rel);
    if ((before & detail::SettledFlag) == 0 || (before & detail::CancelSeenFlag) != 0)
        return Claim::Forward;
    return Claim::Refused;
}

/// The refusal of a second settlement.
auto settledBefore() noexcept -> isoline_error_t*
{
    return invalid("the host call was settled before");
}

/// One reference to a completion, let go of at its end.
class CompletionReference
{
  public:
    /// Adds a reference to @p completion.
    explicit CompletionReference(isoline_host_completion_t& completion) noexcept:
        _completion { isoline_host_completion_copy(&completion) }
    {
    }
    CompletionReference(CompletionReference const&) = delete;
    CompletionReference(CompletionReference&&) = delete;
    CompletionReference& operator=(CompletionReference const&) = delete;
    CompletionReference& operator=(CompletionReference&&) = delete;
    ~CompletionReference() { isoline_host_completion_release(_completion); }

    /// The completion.
    [[nodiscard]] auto get() const noexcept -> isoline_host_completion_t* { return _completion; }

  private:
    isoline_host_completion_t* _completion; ///< The completion held.
};

/// A C result producer: its callback, its context's finalizer, and the store whose errors it parks. Run on
/// the store's thread; finalized when the C++ completion lets go of it, run or not.
struct ProducerBinding
{
    detail::Callback<isoline_error_t*, isoline_component_value_builder_t*> produce; ///< The C producer.
    detail::Finalizer finalizer;                        ///< Finalizes its context.
    std::weak_ptr<detail::ComponentStoreContext> store; ///< Where errors are parked.
};

/// A C cancel callback: its callback, its context's finalizer, and the completion it is called with, held.
struct CancelBinding
{
    /// @param callback The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    /// @param completion What it is called with; held for as long as the binding lives.
    CancelBinding(isoline_host_cancel_callback_t callback,
                  void* context,
                  detail::Finalizer finalizer,
                  isoline_host_completion_t& completion) noexcept:
        callback { callback, context }, finalizer { std::move(finalizer) }, completion { completion }
    {
    }

    detail::Callback<void, isoline_host_completion_t*> callback; ///< The C callback.
    detail::Finalizer finalizer;                                 ///< Finalizes its context.
    CompletionReference completion;                              ///< What it is called with.
};

} // namespace

auto detail::CallbackAsyncComponentFunction::start(
    componentApi::HostComponentContext& host,
    component::canonical::Values args,
    std::shared_ptr<componentApi::IHostCompletion> completion) noexcept
    -> std::expected<void, isoline::api::HostFailure>
{
    return boundary(
        [&]() -> std::expected<void, isoline::api::HostFailure> {
            auto* const context = ComponentStoreContext::of(host.store());
            if (context == nullptr)
                return std::unexpected { embedderFailure(0) };
            auto handle = std::make_unique<isoline_host_completion_t>();
            handle->completion = std::move(completion);
            handle->store = context->weak_from_this();
            auto const arguments = lendValues(args);
            arguments->store = handle->store;
            auto caller = isoline_component_caller_t { .host = &host, .context = context };
            _start(&caller, arguments.get(), handle.release());
            return {};
        },
        [] {
            return std::expected<void, isoline::api::HostFailure> { std::unexpected { embedderFailure(0) } };
        });
}

isoline_host_completion_t* ISOLINE_CALL
isoline_host_completion_copy(isoline_host_completion_t* completion) noexcept
{
    if (completion != nullptr)
        completion->references.fetch_add(1, std::memory_order_relaxed);
    return completion;
}

void ISOLINE_CALL isoline_host_completion_release(isoline_host_completion_t* completion) noexcept
{
    // The last reference ends the C++ completion: unsettled, the call is abandoned.
    if (completion != nullptr && completion->references.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete completion;
}

isoline_error_t* ISOLINE_CALL isoline_host_completion_resolve(isoline_host_completion_t* completion,
                                                              isoline_result_producer_t produce,
                                                              void* context,
                                                              void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    // Finalizes the context unless the C++ completion takes the producer.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (completion == nullptr || produce == nullptr)
                return invalid("isoline_host_completion_resolve: an argument is NULL");
            // Made before the claim: once claimed, the settlement must reach the C++ completion.
            auto binding =
                std::make_shared<ProducerBinding>(ProducerBinding { .produce = { produce, context },
                                                                    .finalizer = std::move(finalize),
                                                                    .store = completion->store });
            switch (claimSettlement(*completion))
            {
                case Claim::Nothing: return nullptr;
                case Claim::Refused: return settledBefore();
                case Claim::Forward: break;
            }
            completion->completion->resolve([binding = std::move(binding)](
                                                isoline::component::canonical::ValueBuilder& results)
                                                -> std::expected<void, isoline::api::HostFailure> {
                return detail::boundary(
                    [&]() -> std::expected<void, isoline::api::HostFailure> {
                        auto const builder = detail::lendValueBuilder(results);
                        builder->store = binding->store;
                        auto* const error = binding->produce(builder.get());
                        if (error == nullptr)
                            return {};
                        auto owned = detail::ErrorPtr { error };
                        auto const store = binding->store.lock();
                        if (!store)
                            return std::unexpected { embedderFailure(0) };
                        return std::unexpected { embedderFailure(store->parkHostError(std::move(owned))) };
                    },
                    [] {
                        return std::expected<void, isoline::api::HostFailure> { std::unexpected {
                            embedderFailure(0) } };
                    });
            });
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_host_completion_fail(isoline_host_completion_t* completion,
                                                           uint32_t embedderCode) noexcept
{
    if (completion == nullptr)
        return invalid("isoline_host_completion_fail: the completion is NULL");
    switch (claimSettlement(*completion))
    {
        case Claim::Nothing: return nullptr;
        case Claim::Refused: return settledBefore();
        case Claim::Forward: break;
    }
    completion->completion->fail(embedderFailure(embedderCode));
    return nullptr;
}

isoline_error_t* ISOLINE_CALL
isoline_host_completion_cancelled(isoline_host_completion_t* completion) noexcept
{
    if (completion == nullptr)
        return invalid("isoline_host_completion_cancelled: the completion is NULL");
    if (completion->store.expired())
        return nullptr;
    // The C++ completion requires the request; the host learns of it only through its cancel callback.
    if ((completion->flags.load(std::memory_order_acquire) & detail::CancelSeenFlag) == 0)
    {
        if ((completion->flags.load(std::memory_order_acquire) & detail::SettledFlag) != 0)
            return settledBefore();
        return invalid("no cancellation of the host call was requested: its cancel callback was not called");
    }
    completion->completion->cancelled();
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_host_completion_on_cancel(isoline_host_completion_t* completion,
                                                                isoline_host_cancel_callback_t callback,
                                                                void* context,
                                                                void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    // Finalizes the context unless the C++ completion takes the callback.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (completion == nullptr || callback == nullptr)
                return invalid("isoline_host_completion_on_cancel: an argument is NULL");
            if (completion->store.expired())
                return nullptr;
            // Made before the claim: once claimed, the registration must reach the C++ completion.
            auto binding =
                std::make_shared<CancelBinding>(callback, context, std::move(finalize), *completion);
            if ((completion->flags.fetch_or(detail::CallbackFlag, std::memory_order_acq_rel)
                 & detail::CallbackFlag)
                != 0)
                return invalid("the host call's cancel callback was registered before");
            completion->completion->onCancel([binding = std::move(binding)] {
                auto* const held = binding->completion.get();
                held->flags.fetch_or(detail::CancelSeenFlag, std::memory_order_acq_rel);
                binding->callback(held);
            });
            return nullptr;
        },
        outOfMemory);
}
