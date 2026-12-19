// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/FloatEnvironment.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::binary::FuncType;
using isoline::binary::testing::code;
using isoline::binary::testing::localGet;
using isoline::binary::testing::ModuleBuilder;
using isoline::reference::ReferenceInterpreter;
using isoline::runtime::F32;
using isoline::runtime::FloatControlWord;
using isoline::runtime::FloatEnvironmentScope;
using isoline::runtime::FloatRestorePolicy;
using isoline::runtime::governedBits;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::hostFloatControlLayout;
using isoline::runtime::ieeeDefaults;
using isoline::runtime::IRoundingMode;
using isoline::runtime::libraryRoundingMode;
using isoline::runtime::readFloatControl;
using isoline::runtime::Store;
using isoline::runtime::V128;
using isoline::runtime::Value;
using isoline::runtime::testing::departFromIeeeDefaults;
using isoline::runtime::testing::HostFloatEnvironment;

namespace
{

/// The smallest positive subnormal f32.
constexpr auto SmallestSubnormal = uint32_t { 0x0000'0001 };

/// The largest finite f32: doubling it overflows.
constexpr auto Largest = uint32_t { 0x7F7F'FFFF };

/// f32 positive infinity.
constexpr auto Infinity = uint32_t { 0x7F80'0000 };

/// The positive canonical f32 NaN.
constexpr auto CanonicalNan = uint32_t { 0x7FC0'0000 };

/// An f32 quiet NaN with a payload besides its quiet bit: DN would replace it by the canonical NaN.
constexpr auto PayloadNan = uint32_t { 0x7FC0'0001 };

/// The canonical f32 NaN with its sign set: DN would clear the sign.
constexpr auto NegativeNan = uint32_t { 0xFFC0'0000 };

/// An f32 signalling NaN (quiet bit clear, payload 1): an operation quiets it, and DN replaces it.
constexpr auto SignalingNan = uint32_t { 0x7F80'0001 };

/// An f32's sign bit.
constexpr auto SignBit = uint32_t { 0x8000'0000 };

/// An f32 NaN's quiet bit.
constexpr auto QuietBit = uint32_t { 0x0040'0000 };

/// f32 1.0.
constexpr auto One = uint32_t { 0x3F80'0000 };

/// f32 -0.0.
constexpr auto NegativeZero = uint32_t { 0x8000'0000 };

/// f32 2^-30: added to 1.0, it rounds to 1.0 to nearest and to the next float up upward.
constexpr auto Tiny = uint32_t { 0x3080'0000 };

/// The bits of @p word the scope governs: control, not the sticky exception flags.
FloatControlWord governed(FloatControlWord word)
{
    return governedBits(hostFloatControlLayout(), word);
}

/// The host's own f32 sum of @p lhs and @p rhs, as the hardware computes it under the control register it
/// finds (volatile, so that the compiler folds nothing).
uint32_t hostAdd(uint32_t lhs, uint32_t rhs)
{
    auto volatile left = std::bit_cast<float>(lhs);
    auto volatile right = std::bit_cast<float>(rhs);
    auto const sum = left + right;
    return std::bit_cast<uint32_t>(sum);
}

/// A module of f32.add (function 0), f32x4.eq (function 1), f32.div (function 2), f32.min (function 3) and
/// f32.max (function 4), instantiated in a store of its own.
class FloatModule
{
  public:
    FloatModule(): _store { {}, isoline::runtime::StoreServices { .allocator = _allocator } }
    {
        constexpr auto TypeF32 = isoline::binary::F32;
        constexpr auto TypeV128 = isoline::binary::V128;
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { TypeF32, TypeF32 }, .results = { TypeF32 } })
            .type(FuncType { .params = { TypeV128, TypeV128 }, .results = { TypeV128 } })
            .function(0, {}, code({ localGet(0), localGet(1), { 0x92 } }))           // f32.add
            .function(1, {}, code({ localGet(0), localGet(1), { 0xFD }, { 0x41 } })) // f32x4.eq
            .function(0, {}, code({ localGet(0), localGet(1), { 0x95 } }))           // f32.div
            .function(0, {}, code({ localGet(0), localGet(1), { 0x96 } }))           // f32.min
            .function(0, {}, code({ localGet(0), localGet(1), { 0x97 } }));          // f32.max
        auto validated = isoline::validate::ValidatedModule::load(
            builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(validated.has_value());
        auto const address = isoline::runtime::instantiate(_store, _interpreter, std::move(*validated), {});
        REQUIRE(address.has_value());
        _address = *address;
    }

    /// f32.add of @p lhs and @p rhs, as the guest computes it.
    [[nodiscard]] uint32_t add(uint32_t lhs, uint32_t rhs)
    {
        return std::get<F32>(call(0, F32 { lhs }, F32 { rhs })).bits;
    }

    /// f32.div of @p lhs by @p rhs, as the guest computes it.
    [[nodiscard]] uint32_t divide(uint32_t lhs, uint32_t rhs)
    {
        return std::get<F32>(call(2, F32 { lhs }, F32 { rhs })).bits;
    }

    /// f32.min of @p lhs and @p rhs, as the guest computes it.
    [[nodiscard]] uint32_t minimum(uint32_t lhs, uint32_t rhs)
    {
        return std::get<F32>(call(3, F32 { lhs }, F32 { rhs })).bits;
    }

    /// f32.max of @p lhs and @p rhs, as the guest computes it.
    [[nodiscard]] uint32_t maximum(uint32_t lhs, uint32_t rhs)
    {
        return std::get<F32>(call(4, F32 { lhs }, F32 { rhs })).bits;
    }

    /// f32x4.eq of @p lhs and @p rhs, splatted to every lane, as the guest computes it: its lowest lane.
    [[nodiscard]] uint32_t equal(uint32_t lhs, uint32_t rhs)
    {
        auto const splat = [](uint32_t bits) {
            auto const pair = (uint64_t { bits } << 32U) | bits;
            return V128 { .lanes = { pair, pair } };
        };
        return static_cast<uint32_t>(std::get<V128>(call(1, splat(lhs), splat(rhs))).lanes[0]);
    }

  private:
    Value call(uint32_t index, Value lhs, Value rhs)
    {
        auto const args = std::vector { lhs, rhs };
        auto results = std::vector<Value>(1);
        auto const address = _store.moduleInstance(_address).functions.at(index);
        auto const invoked = isoline::runtime::invokeChecked(_store, _interpreter, address, args, results);
        REQUIRE(invoked.outcome.has_value());
        return results.front();
    }

    HeapMemoryAllocator _allocator;
    Store _store;
    ReferenceInterpreter _interpreter;
    uint32_t _address = 0;
};

} // namespace

TEST_CASE("FloatEnvironment.layoutRowIsConsistent")
{
    auto const& layout = hostFloatControlLayout();
    CHECK((layout.cleared & layout.set) == 0);
    CHECK((layout.flushes & ~layout.cleared) == 0);
    auto const flushing = FloatControlWord { layout.flushes | layout.cleared };
    CHECK((ieeeDefaults(layout, flushing) & layout.cleared) == 0);
    CHECK((ieeeDefaults(layout, flushing) & layout.set) == layout.set);
    CHECK(ieeeDefaults(layout, ieeeDefaults(layout, flushing)) == ieeeDefaults(layout, flushing));
    CHECK((layout.traps & ~(layout.cleared | layout.set)) == 0);
    CHECK((layout.flags & (layout.cleared | layout.set)) == 0);
    CHECK((layout.rounding & ~layout.cleared) == 0);
    CHECK((layout.alternate & ~layout.cleared) == 0);
    CHECK((layout.defaultNan & ~layout.alternate) == 0);
    CHECK((layout.alternate & (layout.flushes | layout.traps)) == 0);
}

TEST_CASE("FloatEnvironment.pinningNamesTheRow")
{
    // CMake chooses HostFloatEnvironmentPinning with the row: Portable exactly for the portable one, the row
    // of zeros that governs no bit of a register.
    CHECK(isoline::HostFloatEnvironmentPinning == isoline::runtime::pinningOf(hostFloatControlLayout()));
}

TEST_CASE("FloatEnvironment.pinsTheAlternateFloatingPointBits")
{
    // The host turns on what changes results besides rounding and flushing (arm64's DN, and FEAT_AFP's AH,
    // FIZ and NEP), flushes, and rounds upward: inside the scope none of it is set. DN, which every arm64
    // core holds, is checked by the hardware's own sums of NaNs whose payload or sign it would replace (the
    // guest's are canonical whatever DN says, so they cannot show it): IEEE 754's propagation inside the
    // scope, DN's default NaN outside it. A core without FEAT_AFP (Cortex-A53, Neoverse N2, Apple M1) reads
    // AH and FIZ back as zero, so their cases (the guest's f32.min and f32.max of signed zeros and NaN, a sum
    // of subnormals) skip there, counted, after DN's ran. x86-64 has none of these bits.
    auto module = FloatModule {};
    auto const& layout = hostFloatControlLayout();
    if (layout.alternate == 0)
        SKIP("this target's row has no alternate floating-point bits");
    auto const nans = std::to_array<uint32_t>({ PayloadNan, NegativeNan, SignalingNan });
    auto const propagated = std::to_array<uint32_t>({ PayloadNan, NegativeNan, SignalingNan | QuietBit });
    auto const sums = [&] {
        auto bits = nans; // one sum per NaN (MSVC takes no captured array's size as a constant)
        for (auto& bit: bits)
            bit = hostAdd(bit, One);
        return bits;
    };
    CHECK(sums() == propagated);
    auto const host = HostFloatEnvironment {};
    departFromIeeeDefaults();
    auto const departed = readFloatControl();
    REQUIRE((departed & layout.defaultNan) == layout.defaultNan);
    // DN's default NaN, payloads dropped (its sign is AH's: negative where FEAT_AFP's AH is set). Compared
    // whole, not masked: a compiler may mask the sign with fabs, which AH leaves a NaN's sign alone in.
    for (auto const sum: sums())
        CHECK((sum == CanonicalNan || sum == (CanonicalNan | SignBit)));
    {
        auto const scope = FloatEnvironmentScope { libraryRoundingMode() };
        CHECK((readFloatControl() & (layout.alternate | layout.flushes)) == 0);
        CHECK(sums() == propagated);
    }
    CHECK(governed(readFloatControl()) == governed(departed));
    auto const featureAfp = layout.alternate & ~layout.defaultNan;
    if ((departed & featureAfp) != featureAfp)
        SKIP("this core holds none, or not all, of FEAT_AFP's bits (AH, FIZ, NEP): DN alone was checked");
    CHECK(module.minimum(NegativeZero, 0) == NegativeZero);
    CHECK(module.minimum(0, NegativeZero) == NegativeZero);
    CHECK(module.maximum(NegativeZero, 0) == 0);
    CHECK(module.maximum(CanonicalNan, One) == CanonicalNan);
    CHECK(module.maximum(One, CanonicalNan) == CanonicalNan);
    CHECK(module.add(SmallestSubnormal, SmallestSubnormal) == 2 * SmallestSubnormal);
    CHECK(module.add(One, Tiny) == One);
    CHECK(governed(readFloatControl()) == governed(departed));
}

TEST_CASE("FloatEnvironment.scopeRestoresTheHostEnvironment")
{
    auto const host = HostFloatEnvironment {};
    departFromIeeeDefaults();
    auto const departed = readFloatControl();
    {
        auto const scope = FloatEnvironmentScope { libraryRoundingMode() };
        CHECK(std::fegetround() == FE_TONEAREST);
        CHECK(governed(readFloatControl()) == governed(ieeeDefaults(hostFloatControlLayout(), departed)));
        {
            // Nested: the defaults stay, and so does the outer scope's restore.
            auto const nested = FloatEnvironmentScope { libraryRoundingMode() };
            CHECK(std::fegetround() == FE_TONEAREST);
        }
        CHECK(std::fegetround() == FE_TONEAREST);
    }
    CHECK(std::fegetround() == FE_UPWARD);
    CHECK(governed(readFloatControl()) == governed(departed));
}

TEST_CASE("FloatEnvironment.scopeRestoresAFlushingHost")
{
    // The host flushes subnormals but rounds to nearest: only the control register departs.
    auto const host = HostFloatEnvironment {};
    isoline::runtime::writeFloatControl(readFloatControl() | hostFloatControlLayout().flushes);
    // What the register kept: a core without half precision (Cortex-A53) holds FPCR.FZ16 at zero.
    auto const flushing = readFloatControl();
    CHECK(((flushing & hostFloatControlLayout().flushes) != 0) == (hostFloatControlLayout().flushes != 0));
    {
        auto const scope = FloatEnvironmentScope { libraryRoundingMode() };
        CHECK((readFloatControl() & hostFloatControlLayout().flushes) == 0);
    }
    CHECK(std::fegetround() == FE_TONEAREST);
    CHECK(governed(readFloatControl()) == governed(flushing));
}

TEST_CASE("FloatEnvironment.defaultsAreReestablishedOverAFlushingHost")
{
    // What a host function's return does (runtime::HostCallScope): a host that left the rounding mode
    // at nearest but flushes subnormals gets the register's defaults written back all the same.
    auto const host = HostFloatEnvironment {};
    isoline::runtime::writeFloatControl(readFloatControl() | hostFloatControlLayout().flushes);
    auto const flushing = readFloatControl();
    isoline::runtime::establishFloatDefaults(libraryRoundingMode());
    CHECK(std::fegetround() == FE_TONEAREST);
    CHECK((readFloatControl() & hostFloatControlLayout().flushes) == 0);
    CHECK(governed(readFloatControl()) == governed(ieeeDefaults(hostFloatControlLayout(), flushing)));
}

namespace
{

/// The C library's rounding mode, counting its reads.
class CountingRoundingMode final: public IRoundingMode
{
  public:
    [[nodiscard]] int get() const noexcept override
    {
        ++_reads;
        return std::fegetround();
    }

    void set(int mode) noexcept override { std::fesetround(mode); }

    /// How often get() ran.
    [[nodiscard]] int reads() const noexcept { return _reads; }

  private:
    mutable int _reads = 0; ///< The reads so far.
};

} // namespace

TEST_CASE("FloatEnvironment.roundingModeIsReadWhereTheRegisterDeparts")
{
    auto const host = HostFloatEnvironment {};
    auto counting = CountingRoundingMode {};
    {
        auto const scope = FloatEnvironmentScope { counting };
    }
    isoline::runtime::establishFloatDefaults(counting);
    // A register that carries the rounding control and says round-to-nearest answers for the C library:
    // neither the scope nor the defaults read its mode (on x86-64 an x87 store no load forwards from).
    CHECK(counting.reads() == (hostFloatControlLayout().rounding != 0 ? 0 : 2));
    std::fesetround(FE_UPWARD);
    CHECK(isoline::runtime::hostRoundingMode(counting, readFloatControl()) == FE_UPWARD);
    {
        auto const scope = FloatEnvironmentScope { counting };
        CHECK(std::fegetround() == FE_TONEAREST);
    }
    CHECK(std::fegetround() == FE_UPWARD);
}

TEST_CASE("FloatEnvironment.roundingModeRuleOfEveryRow")
{
    auto const host = HostFloatEnvironment {};
    std::fesetround(FE_DOWNWARD);
    auto counting = CountingRoundingMode {};
    // A row whose register carries no rounding control (portable) asks the C library every time, even
    // where the register reads all zero.
    auto const portable = isoline::runtime::FloatControlLayout {};
    CHECK(isoline::runtime::roundingModeUnder(portable, counting, 0) == FE_DOWNWARD);
    CHECK(counting.reads() == 1);
    // A row with rounding control answers round-to-nearest for a register that says so, unread ...
    auto const withRounding = isoline::runtime::FloatControlLayout { .rounding = 0b11 };
    CHECK(isoline::runtime::roundingModeUnder(withRounding, counting, 0) == FE_TONEAREST);
    CHECK(counting.reads() == 1);
    // ... and asks the C library where the register departs.
    CHECK(isoline::runtime::roundingModeUnder(withRounding, counting, 0b01) == FE_DOWNWARD);
    CHECK(counting.reads() == 2);
}

TEST_CASE("FloatEnvironment.guestRoundsToNearestUnderADownwardHost")
{
    auto module = FloatModule {};
    auto const host = HostFloatEnvironment {};
    std::fesetround(FE_DOWNWARD);
    // 1/3 rounds up to nearest (0x3EAAAAAB), and down downward (0x3EAAAAAA).
    constexpr auto Three = uint32_t { 0x4040'0000 };
    CHECK(module.divide(One, Three) == 0x3EAA'AAAB);
    // The host's mode is its own again.
    CHECK(std::fegetround() == FE_DOWNWARD);
}

TEST_CASE("FloatEnvironment.scopeLeavesTheDefaultsAlone")
{
    auto const host = HostFloatEnvironment {};
    auto const before = readFloatControl();
    {
        auto const scope = FloatEnvironmentScope { libraryRoundingMode() };
        CHECK(governed(readFloatControl()) == governed(before));
    }
    CHECK(std::fegetround() == FE_TONEAREST);
    CHECK(governed(readFloatControl()) == governed(before));
}

TEST_CASE("FloatEnvironment.alwaysRestoringScopeGivesTheDefaultsBack")
{
    // A host in the defaults, whose environment code inside the scope departs from them: a scope that
    // switched nothing at entry gives them back all the same when it restores always
    // (ExecutionContextSwitch's), and leaves what that code set where it restores only what it switched
    // (InvocationScope's).
    auto const host = HostFloatEnvironment {};
    auto const before = readFloatControl();
    {
        auto const scope = FloatEnvironmentScope { libraryRoundingMode(), FloatRestorePolicy::Always };
        departFromIeeeDefaults();
    }
    CHECK(std::fegetround() == FE_TONEAREST);
    CHECK(governed(readFloatControl()) == governed(before));
    {
        auto const scope = FloatEnvironmentScope { libraryRoundingMode(), FloatRestorePolicy::WhereSwitched };
        std::fesetround(FE_DOWNWARD);
    }
    CHECK(std::fegetround() == FE_DOWNWARD);
}

TEST_CASE("FloatEnvironment.entryRestoresIeeeDefaults")
{
    auto module = FloatModule {};
    auto const host = HostFloatEnvironment {};
    departFromIeeeDefaults();
    auto const departed = readFloatControl();

    // Round-to-nearest-even, not upward.
    CHECK(module.add(One, Tiny) == One);
    // Subnormals are neither flushed (FTZ) nor read as zero (DAZ).
    CHECK(module.add(SmallestSubnormal, SmallestSubnormal) == 2 * SmallestSubnormal);
    CHECK(module.equal(SmallestSubnormal, 0) == 0);
    CHECK(module.equal(SmallestSubnormal, SmallestSubnormal) == 0xFFFF'FFFF);

    // The embedder's environment is its own again.
    CHECK(std::fegetround() == FE_UPWARD);
    CHECK(governed(readFloatControl()) == governed(departed));
}

TEST_CASE("FloatEnvironment.guestFlagsStayRaised")
{
    // The guest's overflow is status, not control: it stays raised whether or not the scope had to
    // restore the host's control state.
    auto module = FloatModule {};
    auto const host = HostFloatEnvironment {};
    SECTION("in the default environment")
    {
    }
    SECTION("in a departed environment")
    {
        departFromIeeeDefaults();
    }
    std::feclearexcept(FE_ALL_EXCEPT);
    // Read the flags before the assertions, whose own machinery is no part of what is tested.
    auto const sum = module.add(Largest, Largest);
    auto const overflowed = std::fetestexcept(FE_OVERFLOW) != 0;
    CHECK(sum == Infinity);
    CHECK(overflowed);
}

TEST_CASE("FloatEnvironment.hostTrapsDoNotReachTheGuest")
{
    // The host lets float exceptions trap (where its row can); the guest's 0 / 0 is a NaN, not a signal.
    auto module = FloatModule {};
    auto quotient = uint32_t {};
    {
        auto const host = HostFloatEnvironment {};
        auto const& layout = hostFloatControlLayout();
        isoline::runtime::writeFloatControl(ieeeDefaults(layout, readFloatControl()) ^ layout.traps);
        quotient = module.divide(0, 0);
        // No float operation runs here until the host's environment is back.
    }
    CHECK(quotient == CanonicalNan);
}

namespace
{

/// A C library whose fesetround() rewrites the whole control register, its sticky exception flags
/// cleared, as wine's ucrtbase does: what glibc and Microsoft's own leave alone.
class FlagClearingRoundingMode final: public IRoundingMode
{
  public:
    [[nodiscard]] int get() const noexcept override { return std::fegetround(); }

    void set(int mode) noexcept override
    {
        std::fesetround(mode);
        std::feclearexcept(FE_ALL_EXCEPT);
    }
};

/// A store on FlagClearingRoundingMode with one instance: "add" (f32, f32) -> f32, and
/// "add-then-host", which adds and then calls a host function that rounds upward.
class FlagClearingModule
{
  public:
    FlagClearingModule():
        _store { {}, isoline::runtime::StoreServices { .allocator = _allocator, .roundingMode = &_rounding } }
    {
        constexpr auto TypeF32 = isoline::binary::F32;
        auto const host = _store.addHostFunction(
            FuncType {},
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext&,
                   std::span<Value const>,
                   std::span<Value>) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
                    // A host that keeps the flags its own fesetround() might clear: only the store's switch
                    // back, through its rounding mode, is under test.
                    auto flags = std::fexcept_t {};
                    std::fegetexceptflag(&flags, FE_ALL_EXCEPT);
                    std::fesetround(FE_UPWARD);
                    std::fesetexceptflag(&flags, FE_ALL_EXCEPT);
                    return {};
                }));
        REQUIRE(host.has_value());
        auto builder = ModuleBuilder {};
        builder.type(FuncType {})
            .type(FuncType { .params = { TypeF32, TypeF32 }, .results = { TypeF32 } })
            .importFunction("env", "round-upward", 0)
            .function(1, {}, code({ localGet(0), localGet(1), { 0x92 } }))                  // f32.add
            .function(1, {}, code({ localGet(0), localGet(1), { 0x92 }, { 0x10, 0x00 } })); // f32.add; call 0
        auto validated = isoline::validate::ValidatedModule::load(
            builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(validated.has_value());
        auto const imports = std::vector { isoline::runtime::ExternValue {
            .kind = isoline::binary::ExternKind::Func, .address = *host } };
        auto const address =
            isoline::runtime::instantiate(_store, _interpreter, std::move(*validated), imports);
        REQUIRE(address.has_value());
        _address = *address;
    }

    /// Calls function @p index (1: add, 2: add then the host function) with @p lhs and @p rhs.
    /// @return The sum's bits.
    [[nodiscard]] uint32_t call(uint32_t index, uint32_t lhs, uint32_t rhs)
    {
        auto const args = std::vector<Value> { F32 { lhs }, F32 { rhs } };
        auto results = std::vector<Value>(1);
        auto const address = _store.moduleInstance(_address).functions.at(index);
        auto const invoked = isoline::runtime::invokeChecked(_store, _interpreter, address, args, results);
        REQUIRE(invoked.outcome.has_value());
        return std::get<F32>(results.front()).bits;
    }

  private:
    FlagClearingRoundingMode _rounding;
    HeapMemoryAllocator _allocator;
    Store _store;
    ReferenceInterpreter _interpreter;
    uint32_t _address = 0;
};

} // namespace

TEST_CASE("FloatEnvironment.guestFlagsSurviveAFlagClearingRoundingSwitch")
{
    // The rounding mode is switched back after the guest ran (the invocation's end, a host function's
    // return) by a C library that clears the flags: the guest's overflow, read from the register before
    // the switch, is written back after it. Rows whose register holds no flags cannot do that.
    if (hostFloatControlLayout().flags == 0)
        SKIP("the flags are not in this row's register: they stay raised only where fesetround() keeps them");
    auto const host = HostFloatEnvironment {};
    auto module = FlagClearingModule {};
    auto function = uint32_t { 0 };
    SECTION("at the invocation's end, to the host's upward rounding")
    {
        std::fesetround(FE_UPWARD);
        function = 1;
    }
    SECTION("at a host function's return, from its upward rounding")
    {
        function = 2;
    }
    std::feclearexcept(FE_ALL_EXCEPT);
    auto const sum = module.call(function, Largest, Largest);
    auto const overflowed = std::fetestexcept(FE_OVERFLOW) != 0;
    CHECK(sum == Infinity);
    CHECK(overflowed);
}
