// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::runtime
{

/// The host target's floating-point control register, widened to 64 bits: MXCSR on x86-64, FPCR on
/// arm64, nothing (always 0) on the portable fallback.
using FloatControlWord = uint64_t;

/// One target's row: which bits of its control register the IEEE 754 defaults Wasm assumes
/// (round-to-nearest-even, subnormals neither flushed nor treated as zero, no float traps) clear or
/// set. The rounding mode the C library reports (std::fegetround()) is kept apart from it, so that
/// the portable fallback, which has no register, is a row of zeros.
struct FloatControlLayout
{
    FloatControlWord cleared = 0; ///< The bits the defaults clear: rounding mode, flushes, trap enables.
    FloatControlWord set = 0;     ///< The bits the defaults set: x86-64's exception masks.
    /// The bits that flush subnormal results or operands to zero (x86-64 FTZ and DAZ, arm64 FZ and
    /// FZ16), a subset of cleared; 0 where the target cannot control them.
    FloatControlWord flushes = 0;
    /// The bits that, flipped from the defaults, let a float exception trap (x86-64's exception masks,
    /// arm64's trap enables), a subset of cleared or set; 0 where the target has none.
    FloatControlWord traps = 0;
    /// The sticky exception flags the register holds (x86-64 MXCSR's bits 0-5), outside cleared and set:
    /// the flags the scopes carry across a rounding-mode switch that clears them. 0 where the flags live
    /// in another register (arm64's FPSR) or the row has none (portable): there they stay raised only if
    /// the C library's fesetround() leaves them alone, as glibc's does.
    FloatControlWord flags = 0;
    /// The register's rounding control, a subset of cleared, where the register is what the C library's
    /// fesetround() sets and the guest's float operations round by (x86-64 MXCSR's RC, which glibc's and
    /// Microsoft's fesetround() write beside the x87 control word; arm64 FPCR's RMode, the one register):
    /// all zero is round-to-nearest-even. A scope then reads the C library's rounding mode only where these
    /// bits say the host rounds otherwise (hostRoundingMode()). 0 where the register carries none (portable).
    FloatControlWord rounding = 0;
    /// The bits that change what an operation returns other than by rounding or flushing results, a
    /// subset of cleared: arm64's default-NaN mode (FPCR.DN) and its alternate floating-point behaviour
    /// (FEAT_AFP's AH, FIZ and NEP, which read as zero on cores without it); 0 where the target has none.
    FloatControlWord alternate = 0;
    /// The default-NaN bit, a subset of alternate: arm64's FPCR.DN, which every arm64 core holds (unlike
    /// FEAT_AFP's bits), and under which a NaN result loses its operand's payload and sign. 0 where the
    /// target has none.
    FloatControlWord defaultNan = 0;
};

/// Whether a build's float row pins the control register (hostFloatControlLayout()): what the compiled
/// engine requires, since its code never writes the register and so runs under whatever it holds.
/// HostTarget.hpp's HostFloatEnvironmentPinning names the build's, which CMake chooses with the row.
enum class FloatEnvironmentPinning : uint8_t
{
    Portable, ///< The portable row: only the C library's rounding mode is pinned, not the register.
    Pinned,   ///< A row of the target's control register: the IEEE defaults are established in it.
};

/// Whether @p layout pins a control register: Portable for the row of zeros that governs no bit of one (the
/// portable fallback), Pinned for every other. What CMake's HostFloatEnvironmentPinning must agree with.
/// @param layout The target's row.
/// @return The row's pinning.
[[nodiscard]] constexpr FloatEnvironmentPinning pinningOf(FloatControlLayout const& layout) noexcept
{
    return (layout.cleared | layout.set) != 0 ? FloatEnvironmentPinning::Pinned
                                              : FloatEnvironmentPinning::Portable;
}

/// The control bits of @p word that @p layout governs, the sticky exception flags and every other bit
/// aside: what FloatEnvironmentScope restores.
/// @param layout The target's row.
/// @param word A value of the target's control register.
/// @return The bits of @p word in layout.cleared or layout.set.
[[nodiscard]] constexpr FloatControlWord governedBits(FloatControlLayout const& layout,
                                                      FloatControlWord word) noexcept
{
    return word & (layout.cleared | layout.set);
}

/// @p current with the bits @p layout governs taken from @p saved: the control state of @p saved,
/// with the sticky exception flags and every other bit of @p current kept.
/// @param layout The target's row.
/// @param current The register's value now.
/// @param saved The register's value whose control state to restore.
/// @return The register's value to write.
[[nodiscard]] constexpr FloatControlWord withControlOf(FloatControlLayout const& layout,
                                                       FloatControlWord current,
                                                       FloatControlWord saved) noexcept
{
    return governedBits(layout, saved) | (current & ~(layout.cleared | layout.set));
}

/// @p word with the IEEE defaults of @p layout established, every other bit as it was.
/// @param layout The target's row.
/// @param word A value of the target's control register.
/// @return The register's value under the defaults.
[[nodiscard]] constexpr FloatControlWord ieeeDefaults(FloatControlLayout const& layout,
                                                      FloatControlWord word) noexcept
{
    return (word & ~layout.cleared) | layout.set;
}

/// The row of the target Isoline was built for. CMake compiles exactly one of
/// FloatControlX86_64.cpp, FloatControlArm64.cpp and FloatControlPortable.cpp, from the compiler's
/// target architecture. MSVC on arm64, and a build for several architectures at once (a universal
/// macOS build), take the portable row: there only the rounding mode is pinned. On MSVC arm64 that
/// leaves FPCR's FZ, AH, FIZ and NEP unpinned, and FPSR's flags unprotected from a C library whose
/// fesetround() clears them (FloatControlLayout::flags), a known follow-up that must land before Windows
/// arm64 runs compiled code.
/// @return The row.
[[nodiscard]] FloatControlLayout const& hostFloatControlLayout() noexcept;

/// Reads the host's control register.
/// @return Its value; 0 on the portable fallback.
[[nodiscard]] FloatControlWord readFloatControl() noexcept;

/// Writes the host's control register; does nothing on the portable fallback.
/// @param word The value to write.
void writeFloatControl(FloatControlWord word) noexcept;

/// The C library's rounding mode, as the floating-point scopes switch it: the seam a store is given
/// (StoreServices::roundingMode), through which a test stands in a C library whose fesetround()
/// rewrites the whole control register, its sticky flags included, as wine's ucrtbase does.
class IRoundingMode
{
  public:
    virtual ~IRoundingMode() = default;

    /// The calling thread's rounding mode, as std::fegetround() reports it.
    /// @return One of FE_TONEAREST, FE_UPWARD, FE_DOWNWARD and FE_TOWARDZERO.
    [[nodiscard]] virtual int get() const noexcept = 0;

    /// Sets the calling thread's rounding mode, as std::fesetround() does.
    /// @param mode One of FE_TONEAREST, FE_UPWARD, FE_DOWNWARD and FE_TOWARDZERO.
    virtual void set(int mode) noexcept = 0;
};

/// The C library's own: std::fegetround() and std::fesetround(). What a store uses unless its services
/// name another.
/// @return The one instance; it holds no state.
[[nodiscard]] IRoundingMode& libraryRoundingMode() noexcept;

/// The host's rounding mode, as the floating-point scopes switch it: FE_TONEAREST where the target's
/// register (FloatControlLayout::rounding) says round-to-nearest-even, without asking the C library, and
/// @p rounding's otherwise, or always where the register carries no rounding control. What it saves: on
/// x86-64, std::fegetround() reads the x87 control word (fnstcw), whose store no later load can be
/// forwarded from, a stall of every invocation. What it leaves aside: an x87 rounding mode a host set
/// without its fesetround() (fldcw alone) stays the host's while the guest runs; the guest's float
/// operations round by the register.
/// @param rounding How the rounding mode is read.
/// @param control The register's value now (readFloatControl()).
/// @return One of FE_TONEAREST, FE_UPWARD, FE_DOWNWARD and FE_TOWARDZERO.
[[nodiscard]] int hostRoundingMode(IRoundingMode const& rounding, FloatControlWord control) noexcept;

/// hostRoundingMode() under the row @p layout, which need not be the target's: so that every row's rule,
/// a register with rounding control and one without (portable), is tested on whatever host runs the tests.
/// @param layout The row.
/// @param rounding How the rounding mode is read.
/// @param control The register's value under @p layout.
/// @return One of FE_TONEAREST, FE_UPWARD, FE_DOWNWARD and FE_TOWARDZERO.
[[nodiscard]] int roundingModeUnder(FloatControlLayout const& layout,
                                    IRoundingMode const& rounding,
                                    FloatControlWord control) noexcept;

/// Establishes the IEEE defaults on the calling thread: round-to-nearest-even as the C library
/// sees it (std::fesetround()), and the control register's row (ieeeDefaults()). Writes only what
/// differs. What an executor does when a host function returns (HostCallScope), so that a host that
/// changed the environment cannot change the results of the guest code that called it. The register's
/// flags (FloatControlLayout::flags) survive a rounding switch that clears them.
/// @param rounding How the rounding mode is read and set.
void establishFloatDefaults(IRoundingMode& rounding) noexcept;

/// What a FloatEnvironmentScope gives back at its end.
enum class FloatRestorePolicy : uint8_t
{
    /// The host's environment, where the scope switched it at entry: a host already in the defaults costs
    /// no read of the register at exit. What an invocation's scope does (InvocationScope), whose own guest
    /// code cannot change the environment and whose host functions' returns pin the defaults again.
    WhereSwitched,
    /// The host's environment, whatever the scope found at entry: what a switch onto a fiber's context does
    /// (ExecutionContextSwitch), since host code on the fiber may leave another environment at its suspend.
    Always,
};

/// Pins the floating-point environment of the calling thread to the IEEE defaults for as long as it
/// lives, and gives the host its own back at the end: what every invocation of guest code opens
/// (InvocationScope), on every stack, nested ones included, because a host function may change the
/// environment and then re-enter, and what every switch onto a fiber's context opens
/// (ExecutionContextSwitch). It restores what it saved where it began: one opened on a fiber, which may end
/// on another thread after a migration, restores what the fiber's own host code had set there, and nothing
/// where that was the defaults, as the switch onto the fiber left them; the switch restores always
/// (FloatRestorePolicy::Always), and so gives each thread its own back when the fiber suspends or ends, even
/// a thread in the defaults whose fiber's host code left another environment there. A host that rounds
/// upward or flushes subnormals therefore cannot change a Wasm result.
///
/// What it restores is the host's control state: its rounding mode and its row's bits (cleared and
/// set). The sticky exception flags are status, not control: the guest's float operations may raise
/// them, as any of the host's own would, and they stay raised after the scope. Costs one read of the
/// control register at entry, and one of the rounding mode where the register says the host does not
/// round to nearest (hostRoundingMode()); writes happen only where the host's environment differs from
/// the defaults. On the portable row, flushing to zero cannot be controlled
/// and only the rounding mode is pinned.
///
/// No `#pragma STDC FENV_ACCESS` is used. What keeps the compiler from moving a guest's float
/// operation across the scope is the executor boundary: guest code runs only inside the virtual
/// ICodeExecutor::invoke(), which the entry calls after the scope opened and returns from before it
/// closes, and whose operands come from the guest's stacks; the compiler cannot see through the
/// virtual call to move what it does, link-time optimization included.
class FloatEnvironmentScope
{
  public:
    /// Saves the host's environment and establishes the defaults; restores it where it switched it
    /// (FloatRestorePolicy::WhereSwitched).
    /// @param rounding How the rounding mode is read and set; must outlive the scope.
    explicit FloatEnvironmentScope(IRoundingMode& rounding) noexcept;

    /// Saves the host's environment and establishes the defaults.
    /// @param rounding How the rounding mode is read and set; must outlive the scope.
    /// @param policy What it gives back at its end.
    FloatEnvironmentScope(IRoundingMode& rounding, FloatRestorePolicy policy) noexcept;

    /// Restores the host's environment saved at construction, as the policy says. Inline, so that a host
    /// already in the defaults, the common one, pays one compare at exit and no call.
    ~FloatEnvironmentScope()
    {
        if (_restore != Restore::Nothing)
            restore();
    }

    FloatEnvironmentScope(FloatEnvironmentScope const&) = delete;
    FloatEnvironmentScope(FloatEnvironmentScope&&) = delete;
    FloatEnvironmentScope& operator=(FloatEnvironmentScope const&) = delete;
    FloatEnvironmentScope& operator=(FloatEnvironmentScope&&) = delete;

  private:
    /// Saves the host's environment, its register's value @p control under the target's row @p layout, both
    /// read once here, and establishes the defaults.
    /// @param rounding How the rounding mode is read and set; must outlive the scope.
    /// @param policy What it gives back at its end.
    /// @param layout The target's row (hostFloatControlLayout()).
    /// @param control The register's value now (readFloatControl()).
    FloatEnvironmentScope(IRoundingMode& rounding,
                          FloatRestorePolicy policy,
                          FloatControlLayout const& layout,
                          FloatControlWord control) noexcept;

    /// What the scope gives back at its end: decided at entry, so that a host already in the defaults, the
    /// common one, costs no read of the register at exit.
    enum class Restore : uint8_t
    {
        Nothing,     ///< The host's environment was the defaults: nothing was switched.
        Environment, ///< The scope switched the rounding mode or the register: both go back.
        /// Both go back, whatever the scope switched and whatever code inside it left: the rounding mode also
        /// where the host's was round-to-nearest and it departs from that now (FloatRestorePolicy::Always).
        Always,
    };

    /// Gives the host its environment back: the destructor's work where the scope switched it.
    void restore() noexcept;

    IRoundingMode* _rounding;      ///< How the rounding mode is read and set.
    FloatControlWord _hostControl; ///< The host's control register.
    int _hostRounding;             ///< The host's rounding mode (std::fegetround()).
    Restore _restore;              ///< What goes back at the end.
};

} // namespace isoline::runtime
