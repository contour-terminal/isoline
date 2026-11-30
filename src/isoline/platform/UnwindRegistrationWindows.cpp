// SPDX-License-Identifier: Apache-2.0
// The Windows rows of the unwind registration, x64 and arm64: RtlAddFunctionTable over generated code's table
// of RUNTIME_FUNCTIONs, each architecture's layout (functionEntryLayoutOf())
// (compiler::encodeWindowsUnwindInfo()), RtlDeleteFunctionTable when the registration is destroyed, before
// the code is unmapped. The table lies in the sealed code, which outlives the registration.
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <span>

#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/UnwindRegistration.hpp>

// windows.h defines min and max as macros, which break std::numeric_limits<…>::max() and std::min
// wherever they follow it; NOMINMAX leaves them out.
#define NOMINMAX
#include <windows.h>

namespace isoline::platform
{

static_assert(ThisPlatform.unwind == UnwindRegistrationKind::WindowsFunctionTableX64
                  || ThisPlatform.unwind == UnwindRegistrationKind::WindowsFunctionTableArm64,
              "UnwindRegistrationWindows.cpp is the Windows x64 and arm64 rows");

/// This architecture's RUNTIME_FUNCTION, as the encoder lays it out.
constexpr auto ThisFunctionEntry = functionEntryLayoutOf(ThisPlatform.architecture);
static_assert(sizeof(RUNTIME_FUNCTION) == ThisFunctionEntry.bytes,
              "a RUNTIME_FUNCTION is three RVAs on x64 and two on arm64");

namespace
{
    /// One table registered with RtlAddFunctionTable, deleted with it.
    class FunctionTableHandle final: public IUnwindHandle
    {
      public:
        explicit FunctionTableHandle(PRUNTIME_FUNCTION table) noexcept: _table { table } {}
        FunctionTableHandle(FunctionTableHandle const&) = delete;
        FunctionTableHandle(FunctionTableHandle&&) = delete;
        FunctionTableHandle& operator=(FunctionTableHandle const&) = delete;
        FunctionTableHandle& operator=(FunctionTableHandle&&) = delete;
        ~FunctionTableHandle() override { RtlDeleteFunctionTable(_table); }

      private:
        PRUNTIME_FUNCTION _table; ///< The registered table.
    };

    /// RtlAddFunctionTable.
    class WindowsUnwindRegistration final: public IUnwindRegistration
    {
      public:
        [[nodiscard]] std::expected<std::unique_ptr<IUnwindHandle>, int> registerTable(
            Region code, std::span<std::byte const> table) noexcept override
        {
            auto const count = functionTableEntryCount(code, table, ThisFunctionEntry);
            if (!count)
                return std::unexpected { static_cast<int>(ERROR_INVALID_PARAMETER) };
            // The table is read in place, for as long as it is registered: the sealed code holds it.
            auto* const entries = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<std::byte*>(table.data()));
            if (RtlAddFunctionTable(entries, *count, reinterpret_cast<DWORD64>(code.base)) == FALSE)
                return std::unexpected { static_cast<int>(ERROR_INVALID_PARAMETER) };
            try
            {
                return std::make_unique<FunctionTableHandle>(entries);
            }
            catch (std::bad_alloc const&)
            {
                RtlDeleteFunctionTable(entries);
                return std::unexpected { static_cast<int>(ERROR_NOT_ENOUGH_MEMORY) };
            }
        }
    };
} // namespace

std::unique_ptr<IUnwindRegistration> makeSystemUnwindRegistration()
{
    return std::make_unique<WindowsUnwindRegistration>();
}

} // namespace isoline::platform
