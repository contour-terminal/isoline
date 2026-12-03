// SPDX-License-Identifier: Apache-2.0
// The Windows row of the control-flow guard: whether the process enforces Control Flow Guard
// (GetProcessMitigationPolicy, probed once), and marking generated code's call targets valid
// (SetProcessValidCallTargets). A process built without /guard:cf enforces none, and neither does wine, so
// there sealing marks nothing (ControlFlowGuardSealTable's Off row).
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <span>
#include <vector>

#include <isoline/platform/ControlFlowGuard.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>

// windows.h defines min and max as macros, which break std::numeric_limits<…>::max() and std::min
// wherever they follow it; NOMINMAX leaves them out.
#define NOMINMAX
#include <windows.h>

namespace isoline::platform
{

static_assert(ThisPlatform.controlFlowGuard == ControlFlowGuardKind::Windows,
              "ControlFlowGuardWindows.cpp is the Windows Control Flow Guard row");

namespace
{
    /// SetProcessValidCallTargets' signature (memoryapi.h; Windows 10 and later, in kernelbase.dll).
    using SetProcessValidCallTargetsFunction =
        BOOL(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, PCFG_CALL_TARGET_INFO);

    /// Calls @p setValidCallTargets, the address GetProcAddress gave, without a Control Flow Guard check of
    /// the call. The function that decides which addresses Control Flow Guard admits is the one an attacker's
    /// indirect call must never reach, and Windows need not admit it as an indirect-call target (export
    /// suppression); a checked call of it would then fail fast (0xC0000409) in every enforcing process. An
    /// import would be an unchecked call too, but would keep the binary from loading where the function is
    /// missing. Only this one call goes unchecked: the pointer is GetProcAddress's, never data.
    /// @param setValidCallTargets SetProcessValidCallTargets.
    /// @param code The region whose call targets are marked.
    /// @param targets Its call targets, relative to @p code's base.
    /// Never inlined, so that an optimized /guard:cf build cannot fold the unchecked call into its checked
    /// caller (where the caller's attribute, not this one's, would decide whether it is checked).
    /// @return What SetProcessValidCallTargets returned.
    __declspec(noinline) __declspec(guard(nocf)) BOOL
    callUnchecked(SetProcessValidCallTargetsFunction setValidCallTargets,
                  Region code,
                  std::span<CFG_CALL_TARGET_INFO> targets) noexcept
    {
        return setValidCallTargets(GetCurrentProcess(),
                                   code.base,
                                   static_cast<SIZE_T>(code.bytes),
                                   static_cast<ULONG>(targets.size()),
                                   targets.data());
    }

    /// Windows' Control Flow Guard, as the process enforces it.
    class WindowsControlFlowGuard final: public IControlFlowGuard
    {
      public:
        WindowsControlFlowGuard() noexcept: _enforcement { probe() } {}

        [[nodiscard]] ControlFlowGuardEnforcement enforcement() const noexcept override
        {
            return _enforcement;
        }

        [[nodiscard]] std::expected<void, int> markCallTargets(
            Region code, std::span<uint32_t const> offsets) noexcept override
        {
            // No target: every address of the pages is already invalid (PAGE_TARGETS_INVALID), so there is
            // nothing to mark, and native Windows refuses a call with no offsets (code with no entry, CI).
            if (offsets.empty())
                return {};
            // Resolved where it is called: only an enforcing process ever calls it, and an older system or
            // wine may lack it.
            auto* const module = GetModuleHandleW(L"kernelbase.dll");
            auto const procedure =
                module != nullptr ? GetProcAddress(module, "SetProcessValidCallTargets") : nullptr;
            if (procedure == nullptr)
                return std::unexpected { static_cast<int>(ERROR_PROC_NOT_FOUND) };
            auto targets = std::vector<CFG_CALL_TARGET_INFO> {};
            try
            {
                targets.reserve(offsets.size());
            }
            catch (std::bad_alloc const&)
            {
                return std::unexpected { static_cast<int>(ERROR_NOT_ENOUGH_MEMORY) };
            }
            for (auto const offset: offsets)
                targets.push_back(CFG_CALL_TARGET_INFO { .Offset = offset, .Flags = CFG_CALL_TARGET_VALID });
            auto const setValidCallTargets =
                reinterpret_cast<SetProcessValidCallTargetsFunction>(reinterpret_cast<void (*)()>(procedure));
            if (callUnchecked(setValidCallTargets, code, targets) == FALSE)
                return std::unexpected { static_cast<int>(GetLastError()) };
            return {};
        }

      private:
        /// Whether the process enforces Control Flow Guard: Off where the policy cannot be read.
        [[nodiscard]] static ControlFlowGuardEnforcement probe() noexcept
        {
            auto policy = PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY {};
            if (GetProcessMitigationPolicy(
                    GetCurrentProcess(), ProcessControlFlowGuardPolicy, &policy, sizeof(policy))
                == FALSE)
                return ControlFlowGuardEnforcement::Off;
            return policy.EnableControlFlowGuard != 0 ? ControlFlowGuardEnforcement::On
                                                      : ControlFlowGuardEnforcement::Off;
        }

        ControlFlowGuardEnforcement _enforcement; ///< Probed at construction.
    };
} // namespace

std::unique_ptr<IControlFlowGuard> makeSystemControlFlowGuard()
{
    return std::make_unique<WindowsControlFlowGuard>();
}

} // namespace isoline::platform
