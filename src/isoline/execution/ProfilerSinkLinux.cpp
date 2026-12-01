// SPDX-License-Identifier: Apache-2.0
// Linux's host profiler system (execution/CMakeLists.txt selects this row): the system calls under
// FileProfilerSink (ProfilerFiles.hpp), and nothing more, so that every decision is the sink's and tested
// over a recording system. A file opens never following a symbolic link (O_NOFOLLOW), and appending; afresh
// it is also emptied (O_TRUNC), else what it holds is kept. Its mapping, perf's marker, is made once and
// released with the file.
#include <sys/mman.h>
#include <sys/syscall.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <expected>
#include <memory>
#include <span>
#include <string>

#include <fcntl.h>
#include <unistd.h>

#include <isoline/execution/ProfilerFiles.hpp>

namespace isoline::execution
{

namespace
{
    /// The open flags of @p creation.
    [[nodiscard]] int openFlagsOf(FileCreation creation) noexcept
    {
        constexpr auto Always = O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC;
        return creation == FileCreation::Afresh ? Always | O_TRUNC : Always;
    }

    /// An open file descriptor, and its mapping once made.
    class PosixProfilerFile final: public IProfilerFileHandle
    {
      public:
        explicit PosixProfilerFile(int descriptor) noexcept: _descriptor { descriptor } {}
        PosixProfilerFile(PosixProfilerFile const&) = delete;
        PosixProfilerFile(PosixProfilerFile&&) = delete;
        PosixProfilerFile& operator=(PosixProfilerFile const&) = delete;
        PosixProfilerFile& operator=(PosixProfilerFile&&) = delete;

        ~PosixProfilerFile() override
        {
            if (_mapping != nullptr)
                ::munmap(_mapping, _mappingBytes);
            ::close(_descriptor);
        }

        [[nodiscard]] std::expected<std::size_t, FileFailure> write(std::span<std::byte const> bytes) override
        {
            auto const written = ::write(_descriptor, bytes.data(), bytes.size());
            if (written < 0)
                return std::unexpected { errno == EINTR ? FileFailure::Interrupted : FileFailure::Refused };
            return static_cast<std::size_t>(written);
        }

        [[nodiscard]] std::expected<void, FileFailure> mapExecutable() override
        {
            if (_mapping != nullptr)
                return {};
            auto const bytes = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
            auto* const mapped = ::mmap(nullptr, bytes, PROT_READ | PROT_EXEC, MAP_PRIVATE, _descriptor, 0);
            if (mapped == MAP_FAILED)
                return std::unexpected { FileFailure::Refused };
            _mapping = mapped;
            _mappingBytes = bytes;
            return {};
        }

      private:
        int _descriptor;
        void* _mapping = nullptr;
        std::size_t _mappingBytes = 0;
    };

    /// Linux's files, process, threads and clock.
    class PosixProfilerSystem final: public IProfilerSystem
    {
      public:
        [[nodiscard]] uint32_t processId() const noexcept override
        {
            return static_cast<uint32_t>(::getpid());
        }

        [[nodiscard]] uint32_t threadId() const noexcept override
        {
            return static_cast<uint32_t>(::syscall(SYS_gettid));
        }

        [[nodiscard]] uint64_t timestamp() const noexcept override
        {
            auto now = timespec {};
            ::clock_gettime(CLOCK_MONOTONIC, &now);
            return (static_cast<uint64_t>(now.tv_sec) * 1'000'000'000U) + static_cast<uint64_t>(now.tv_nsec);
        }

        [[nodiscard]] std::expected<std::unique_ptr<IProfilerFileHandle>, FileFailure> open(
            std::string const& path, FileCreation creation) override
        {
            auto const descriptor = ::open(path.c_str(), openFlagsOf(creation), 0644);
            if (descriptor < 0)
                return std::unexpected { FileFailure::Refused };
            return std::make_unique<PosixProfilerFile>(descriptor);
        }
    };
} // namespace

std::expected<std::unique_ptr<IProfilerSystem>, ProfilerError> hostProfilerSystem()
{
    return std::make_unique<PosixProfilerSystem>();
}

} // namespace isoline::execution
