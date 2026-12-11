// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/FloatEnvironment.hpp>

#include <cfenv>

namespace isoline::runtime
{

namespace
{
    /// The C library's rounding mode, std::fegetround() and std::fesetround().
    class LibraryRoundingMode final: public IRoundingMode
    {
      public:
        [[nodiscard]] int get() const noexcept override { return std::fegetround(); }
        void set(int mode) noexcept override { std::fesetround(mode); }
    };

} // namespace

IRoundingMode& libraryRoundingMode() noexcept
{
    static auto instance = LibraryRoundingMode {};
    return instance;
}

// Every path reads the register before it switches the rounding mode, and writes it after the switch
// whenever one ran: a C library may implement fesetround() by rewriting the whole register, its sticky
// flags included (wine's ucrtbase clears them), and the write puts the flags read before back.

int roundingModeUnder(FloatControlLayout const& layout,
                      IRoundingMode const& rounding,
                      FloatControlWord control) noexcept
{
    if (layout.rounding != 0 && (control & layout.rounding) == 0)
        return FE_TONEAREST;
    return rounding.get();
}

int hostRoundingMode(IRoundingMode const& rounding, FloatControlWord control) noexcept
{
    return roundingModeUnder(hostFloatControlLayout(), rounding, control);
}

void establishFloatDefaults(IRoundingMode& rounding) noexcept
{
    auto const control = readFloatControl();
    auto const rounded = hostRoundingMode(rounding, control) != FE_TONEAREST;
    if (rounded)
        rounding.set(FE_TONEAREST);
    if (auto const defaults = ieeeDefaults(hostFloatControlLayout(), control); rounded || defaults != control)
        writeFloatControl(defaults);
}

// The rounding mode goes first: where the C library also sets it in the control register (glibc's
// x86-64 fesetround() writes MXCSR besides the x87 control word), the register's write then wins at
// entry, and the saved register's control bits at exit, even where the host had the two disagree.
FloatEnvironmentScope::FloatEnvironmentScope(IRoundingMode& rounding) noexcept:
    FloatEnvironmentScope { rounding, FloatRestorePolicy::WhereSwitched }
{
}

FloatEnvironmentScope::FloatEnvironmentScope(IRoundingMode& rounding, FloatRestorePolicy policy) noexcept:
    FloatEnvironmentScope { rounding, policy, hostFloatControlLayout(), readFloatControl() }
{
}

FloatEnvironmentScope::FloatEnvironmentScope(IRoundingMode& rounding,
                                             FloatRestorePolicy policy,
                                             FloatControlLayout const& layout,
                                             FloatControlWord control) noexcept:
    _rounding { &rounding },
    _hostControl { control },
    _hostRounding { roundingModeUnder(layout, rounding, control) },
    _restore { policy == FloatRestorePolicy::Always ? Restore::Always : Restore::Nothing }
{
    auto const rounded = _hostRounding != FE_TONEAREST;
    if (rounded)
        _rounding->set(FE_TONEAREST);
    if (auto const defaults = ieeeDefaults(layout, _hostControl); rounded || defaults != _hostControl)
    {
        writeFloatControl(defaults);
        if (_restore == Restore::Nothing)
            _restore = Restore::Environment;
    }
}

void FloatEnvironmentScope::restore() noexcept
{
    // Read before the rounding switch, which may clear the guest's flags (the file's comment above).
    auto const& layout = hostFloatControlLayout();
    auto const current = readFloatControl();
    // A host that rounds to nearest gets it back only where code inside the scope departed from it, which
    // only an always-restoring scope asks: of the register first, as at entry (hostRoundingMode()).
    if (_hostRounding != FE_TONEAREST
        || (_restore == Restore::Always && roundingModeUnder(layout, *_rounding, current) != FE_TONEAREST))
        _rounding->set(_hostRounding);
    writeFloatControl(withControlOf(layout, current, _hostControl));
}

} // namespace isoline::runtime
