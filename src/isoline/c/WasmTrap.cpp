// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's traps, as far as instantiation needs them: made with a message, read, and deleted. Task 15 gives
// them the call failure, their identity across a callback, and the rest of wasm.h's trap family.
#include <memory>
#include <string_view>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Instance.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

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
        [] { return static_cast<wasm_trap_t*>(nullptr); });
}

void wasm_trap_delete(wasm_trap_t* trap)
{
    detail::boundary([&] { delete trap; }, [] {});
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
