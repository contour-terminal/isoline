// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <expected>
#include <functional>

#include <pthread.h>
#include <unistd.h>

#include <isoline/runtime/testing/SmallStackThread.hpp>

namespace isoline::runtime::testing
{

namespace
{
    /// The thread's entry: runs the work its argument points at.
    void* runWork(void* work)
    {
        (*static_cast<std::function<void()>*>(work))();
        return nullptr;
    }

    /// This system's page size; 0 when it names none.
    [[nodiscard]] std::size_t pageBytes() noexcept
    {
        auto const page = sysconf(_SC_PAGESIZE);
        return page <= 0 ? 0 : static_cast<std::size_t>(page);
    }
} // namespace

std::expected<void, SmallStackError> runOnSmallStack(std::size_t stackBytes,
                                                     std::function<void()> const& work)
{
    auto attributes = pthread_attr_t {};
    if (pthread_attr_init(&attributes) != 0)
        return std::unexpected { SmallStackError::Unavailable };
    // The thread takes its argument as a void*: a copy of the work this frame owns, alive until the join.
    auto task = work;
    auto thread = pthread_t {};
    auto const created = pthread_attr_setstacksize(&attributes, wholePages(stackBytes, pageBytes())) == 0
                         && pthread_create(&thread, &attributes, &runWork, &task) == 0;
    pthread_attr_destroy(&attributes);
    if (!created)
        return std::unexpected { SmallStackError::Unavailable };
    pthread_join(thread, nullptr);
    return {};
}

} // namespace isoline::runtime::testing
