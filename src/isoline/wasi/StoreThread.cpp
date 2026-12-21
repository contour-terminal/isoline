// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/StoreThread.hpp>

#include <isoline/meta/Check.hpp>

namespace isoline::wasi
{

void requireStoreOnLoopThread(core::net::EventLoop const& loop) noexcept
{
    ISOLINE_PRECONDITION(storeThreadOf(loop) == StoreThread::LoopThread);
}

} // namespace isoline::wasi
