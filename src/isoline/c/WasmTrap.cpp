// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's traps and frames. A trap's copies are the same trap, its host info each object's own; Isoline
// records no backtraces (plan P17a, D2), so a trap has no origin and an empty trace, and no frame is ever
// made.
#include <memory>
#include <string_view>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Func.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/detail/Vector.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// No trap: what a function returns that cannot give one.
auto noTrap() noexcept -> wasm_trap_t*
{
    return nullptr;
}

} // namespace

wasm_trap_t* wasm_trap_new(wasm_store_t* store, wasm_message_t const* message)
{
    return detail::boundary(
        [&]() -> wasm_trap_t* {
            if (store == nullptr || message == nullptr || (message->data == nullptr && message->size != 0))
                return nullptr;
            auto const text =
                message->size == 0 ? std::string_view {} : std::string_view { message->data, message->size };
            return std::make_unique<wasm_trap_t>(text).release();
        },
        noTrap);
}

void wasm_trap_delete(wasm_trap_t* trap)
{
    detail::boundary(
        [&] {
            if (trap != detail::hostMemoryExhaustedTrap())
                delete trap;
        },
        [] {});
}

wasm_trap_t* wasm_trap_copy(wasm_trap_t const* trap)
{
    return detail::boundary([&] { return trap == nullptr ? nullptr : detail::cloneOf(*trap).release(); },
                            noTrap);
}

bool wasm_trap_same(wasm_trap_t const* first, wasm_trap_t const* second)
{
    return detail::boundary([&] { return first != nullptr && second != nullptr && first->isSame(*second); },
                            [] { return false; });
}

void* wasm_trap_get_host_info(wasm_trap_t const* trap)
{
    return detail::boundary([&] { return trap == nullptr ? nullptr : trap->hostInfo(); },
                            [] { return static_cast<void*>(nullptr); });
}

void wasm_trap_set_host_info(wasm_trap_t* trap, void* info)
{
    detail::boundary(
        [&] {
            if (trap != nullptr && trap != detail::hostMemoryExhaustedTrap())
                trap->setHostInfo(info, detail::Finalizer { nullptr, nullptr });
        },
        [] {});
}

void wasm_trap_set_host_info_with_finalizer(wasm_trap_t* trap, void* info, void (*finalizer)(void*))
{
    detail::boundary(
        [&] {
            // With nowhere to keep it (NULL, or the immortal trap), the finalizer runs at once.
            auto owned = detail::Finalizer { finalizer, info };
            if (trap != nullptr && trap != detail::hostMemoryExhaustedTrap())
                trap->setHostInfo(info, std::move(owned));
        },
        [] {});
}

void wasm_trap_message(wasm_trap_t const* trap, wasm_message_t* out)
{
    detail::boundary(
        [&] {
            if (out == nullptr)
                return;
            if (trap == nullptr)
            {
                detail::emptyVector(out);
                return;
            }
            auto const message = trap->message();
            wasm_byte_vec_new(out, message.size(), message.data());
        },
        [&] { detail::emptyVector(out); });
}

wasm_frame_t* wasm_trap_origin(wasm_trap_t const* /*trap*/)
{
    return detail::boundary([] { return static_cast<wasm_frame_t*>(nullptr); },
                            [] { return static_cast<wasm_frame_t*>(nullptr); });
}

void wasm_trap_trace(wasm_trap_t const* /*trap*/, wasm_frame_vec_t* out)
{
    detail::boundary([&] { detail::emptyVector(out); }, [&] { detail::emptyVector(out); });
}

// --- frames: none is ever made, so each function has only NULL to answer --------------

void wasm_frame_delete(wasm_frame_t* frame)
{
    detail::boundary([&] { delete frame; }, [] {});
}

wasm_frame_t* wasm_frame_copy(wasm_frame_t const* frame)
{
    return detail::boundary([&] { return frame == nullptr ? nullptr : detail::cloneOf(*frame).release(); },
                            [] { return static_cast<wasm_frame_t*>(nullptr); });
}

wasm_instance_t* wasm_frame_instance(wasm_frame_t const* /*frame*/)
{
    return detail::boundary([] { return static_cast<wasm_instance_t*>(nullptr); },
                            [] { return static_cast<wasm_instance_t*>(nullptr); });
}

uint32_t wasm_frame_func_index(wasm_frame_t const* /*frame*/)
{
    return detail::boundary([] { return uint32_t { 0 }; }, [] { return uint32_t { 0 }; });
}

size_t wasm_frame_func_offset(wasm_frame_t const* /*frame*/)
{
    return detail::boundary([] { return size_t { 0 }; }, [] { return size_t { 0 }; });
}

size_t wasm_frame_module_offset(wasm_frame_t const* /*frame*/)
{
    return detail::boundary([] { return size_t { 0 }; }, [] { return size_t { 0 }; });
}
