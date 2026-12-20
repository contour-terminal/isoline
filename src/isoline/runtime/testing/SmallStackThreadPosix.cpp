// SPDX-License-Identifier: Apache-2.0
#include <sys/mman.h>

#include <cstddef>
#include <expected>
#include <functional>
#include <utility>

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

    /// A thread's stack of its own, a guard page below it, unmapped on destruction. The thread is given it
    /// (pthread_attr_setstack) rather than a size: glibc hands a thread asking for a size a cached stack of
    /// an exited thread of up to four times that size, so that a thread asking for 3 MiB after one of the
    /// default 8 MiB ran gets 8 MiB, and a store fitted to it nests past what the test bounds.
    class OwnStack
    {
      public:
        /// Maps @p usableBytes of stack (whole pages) and a guard page of @p pageBytes below it.
        /// @return The stack; or none when the system refuses the mapping or the guard.
        [[nodiscard]] static std::expected<OwnStack, SmallStackError> map(std::size_t usableBytes,
                                                                          std::size_t pageBytes) noexcept
        {
            auto const total = usableBytes + pageBytes;
            auto* const mapped =
                ::mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mapped == MAP_FAILED)
                return std::unexpected { SmallStackError::Unavailable };
            auto stack = OwnStack { static_cast<std::byte*>(mapped), total, pageBytes };
            if (pageBytes != 0 && ::mprotect(mapped, pageBytes, PROT_NONE) != 0)
                return std::unexpected { SmallStackError::Unavailable };
            return stack;
        }

        OwnStack(OwnStack const&) = delete;
        OwnStack& operator=(OwnStack const&) = delete;
        OwnStack(OwnStack&& other) noexcept:
            _mapping { std::exchange(other._mapping, nullptr) },
            _bytes { std::exchange(other._bytes, 0) },
            _lowest { std::exchange(other._lowest, nullptr) }
        {
        }
        OwnStack& operator=(OwnStack&&) = delete;

        ~OwnStack()
        {
            if (_mapping != nullptr)
                ::munmap(_mapping, _bytes);
        }

        /// The stack's lowest usable address, above the guard.
        [[nodiscard]] void* lowest() const noexcept { return _lowest; }

      private:
        OwnStack(std::byte* mapping, std::size_t bytes, std::size_t guardBytes) noexcept:
            _mapping { mapping }, _bytes { bytes }, _lowest { mapping + guardBytes }
        {
        }

        std::byte* _mapping; ///< The whole mapping, the guard's page first.
        std::size_t _bytes;  ///< Its size.
        std::byte* _lowest;  ///< The usable stack's lowest address.
    };
} // namespace

std::expected<void, SmallStackError> runOnSmallStack(std::size_t stackBytes,
                                                     std::function<void()> const& work)
{
    auto const page = pageBytes();
    auto const usable = wholePages(stackBytes, page);
    auto stack = OwnStack::map(usable, page);
    if (!stack)
        return std::unexpected { stack.error() };
    auto attributes = pthread_attr_t {};
    if (pthread_attr_init(&attributes) != 0)
        return std::unexpected { SmallStackError::Unavailable };
    // The thread takes its argument as a void*: a copy of the work this frame owns, alive until the join.
    auto task = work;
    auto thread = pthread_t {};
    auto const created = pthread_attr_setstack(&attributes, stack->lowest(), usable) == 0
                         && pthread_create(&thread, &attributes, &runWork, &task) == 0;
    pthread_attr_destroy(&attributes);
    if (!created)
        return std::unexpected { SmallStackError::Unavailable };
    pthread_join(thread, nullptr);
    return {};
}

} // namespace isoline::runtime::testing
