// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/PausedGuestStack.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols
{

namespace
{
    using debug::DebugError;

    /// The memory that C and C++ use.
    constexpr auto Memory = uint32_t { 0 };

    /// The low @p size bytes of @p bits, little endian, whatever the host's order is.
    void put(uint64_t bits, std::span<std::byte> into)
    {
        for (auto& byte: into)
        {
            byte = static_cast<std::byte>(bits);
            bits >>= 8U;
        }
    }

    /// The number whose bytes @p from are, little endian.
    [[nodiscard]] uint64_t get(std::span<std::byte const> from)
    {
        auto bits = uint64_t { 0 };
        for (auto const byte: from | std::views::reverse)
            bits = (bits << 8U) | std::to_integer<uint64_t>(byte);
        return bits;
    }

    /// The bytes of a number or a vector.
    /// @return Them; nothing for a reference.
    [[nodiscard]] std::optional<WasmBits> bitsOf(api::Value const& value)
    {
        return std::visit(
            []<typename T>(T const& held) -> std::optional<WasmBits> {
                if constexpr (std::same_as<T, api::Ref>)
                    return std::nullopt;
                else
                {
                    auto bits = WasmBits {};
                    if constexpr (std::same_as<T, api::V128>)
                    {
                        bits.size = WasmValueSize;
                        put(held.lanes[0], std::span { bits.bytes }.first<8>());
                        put(held.lanes[1], std::span { bits.bytes }.last<8>());
                    }
                    else
                    {
                        bits.size = sizeof(held.bits);
                        put(held.bits, std::span { bits.bytes }.first<sizeof(held.bits)>());
                    }
                    return bits;
                }
            },
            value);
    }

    /// What a reference is, one row per api::RefKind enumerator, in enumerator order.
    constexpr auto ReferenceKinds = std::to_array<WasmValueKind>({
        WasmValueKind::Null,
        WasmValueKind::Function,
        WasmValueKind::Host,
        WasmValueKind::Exception,
        WasmValueKind::Struct,
        WasmValueKind::Array,
        WasmValueKind::I31,
    });

    static_assert(ReferenceKinds.size()
                      == static_cast<std::size_t>(std::to_underlying(runtime::LastRefKind)) + 1,
                  "ReferenceKinds must hold one kind per RefKind");

    /// The numbers and the vector, one row per alternative of api::Value before the reference, in their
    /// order.
    constexpr auto NumberKinds = std::to_array<WasmValueKind>({ WasmValueKind::I32,
                                                                WasmValueKind::I64,
                                                                WasmValueKind::F32,
                                                                WasmValueKind::F64,
                                                                WasmValueKind::V128 });

    static_assert(std::same_as<std::variant_alternative_t<NumberKinds.size(), api::Value>, api::Ref>,
                  "NumberKinds must hold one kind per number and vector");

    /// A value as the machine has it.
    [[nodiscard]] WasmValue machineValue(debug::DebugValue const& value)
    {
        auto const* const held = std::get_if<api::Value>(&value);
        if (held == nullptr)
            return { .kind = WasmValueKind::Exception };
        if (auto const* const reference = std::get_if<api::Ref>(held))
            return { .kind = ReferenceKinds.at(std::to_underlying(reference->kind)) };
        return { .kind = NumberKinds.at(held->index()), .bits = bitsOf(*held).value() };
    }

    /// The value of the type of @p old that has the bytes @p bits.
    /// @return It; NoSuchValue where the old one is a reference, WrongSize where the type has another size.
    [[nodiscard]] std::expected<api::Value, WriteError> valueLike(api::Value const& old, WasmBits const& bits)
    {
        auto const had = bitsOf(old);
        if (!had.has_value())
            return std::unexpected { WriteError::NoSuchValue };
        if (had->size != bits.size)
            return std::unexpected { WriteError::WrongSize };
        auto value = old;
        std::visit(
            [&bits]<typename T>(T& held) {
                if constexpr (std::same_as<T, api::V128>)
                    held.lanes = { get(std::span { bits.bytes }.template first<8>()),
                                   get(std::span { bits.bytes }.template last<8>()) };
                else if constexpr (!std::same_as<T, api::Ref>)
                    held.bits = static_cast<decltype(held.bits)>(
                        get(std::span { bits.bytes }.template first<sizeof(held.bits)>()));
            },
            value);
        return value;
    }
} // namespace

/// Finds the functions that pointers lead to.
class PausedGuestStack::Functions
{
  public:
    Functions(debug::PausedGuest& guest, api::Module const& module): _guest { &guest }, _module { module } {}

    /// Whether a frame, or a function, of an instance is the module's.
    [[nodiscard]] bool isOfModule(uint32_t instance) const
    {
        auto const* const module = _guest->moduleOf(instance);
        return module != nullptr && module->code() == _module.code();
    }

    /// IGuest::functionAt() of a frame of @p instance.
    [[nodiscard]] std::optional<uint64_t> at(uint32_t instance, uint64_t tableIndex)
    {
        // Of several tables nothing says which one a pointer is an index of.
        if (_guest->tableSize(instance, 1).has_value())
            return std::nullopt;
        auto const roots = api::RootScope { _guest->store() };
        auto const element = _guest->tableElement(instance, 0, tableIndex);
        auto const* const value = element.has_value() ? std::get_if<api::Value>(&*element) : nullptr;
        auto const* const reference = value != nullptr ? std::get_if<api::Ref>(value) : nullptr;
        if (reference == nullptr)
            return std::nullopt;
        auto const function = _guest->definitionOf(*reference);
        if (!function.has_value() || !isOfModule(function->instance))
            return std::nullopt;
        if (!_map.has_value())
            _map = debug::CodeMap::of(_module).value();
        auto const first = _map->locationOf(function->function, 0).value();
        return uint64_t { first.offset } - _map->codeSectionOffset();
    }

  private:
    debug::PausedGuest* _guest;
    api::Module _module;
    std::optional<debug::CodeMap> _map; ///< Nothing before the first function is found.
};

namespace
{
    /// What a frame has between two turns: nothing.
    class NothingToRead final: public IGuest
    {
      public:
        [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t /*address*/,
                                                                std::span<std::byte> /*into*/) override
        {
            return std::unexpected { ReadError::NoMemory };
        }
        [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace /*space*/, uint32_t /*index*/) override
        {
            return std::nullopt;
        }
        [[nodiscard]] std::expected<void, WriteError> writeMemory(
            uint64_t /*address*/, std::span<std::byte const> /*from*/) override
        {
            return std::unexpected { WriteError::NotWritable };
        }
        [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace /*space*/,
                                                                uint32_t /*index*/,
                                                                WasmBits const& /*value*/) override
        {
            return std::unexpected { WriteError::NotWritable };
        }
        [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t /*tableIndex*/) override
        {
            return std::nullopt;
        }
    };
} // namespace

/// The guest as one frame sees it.
class PausedGuestStack::Frame final: public IGuest
{
  public:
    /// @param guest The guest.
    /// @param waiting The stack the frame is of; null for the guest's own.
    /// @param functions What finds functions; must outlive this.
    /// @param frame The number of the frame, which is one of the guest's code.
    /// @param instance Its instance.
    Frame(debug::PausedGuest& guest,
          debug::SuspendedStack const* waiting,
          Functions& functions,
          uint32_t frame,
          uint32_t instance):
        _guest { &guest },
        _waiting { waiting },
        _functions { &functions },
        _frame { frame },
        _instance { instance }
    {
    }

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t address,
                                                            std::span<std::byte> into) override
    {
        return _guest->readMemory(_instance, Memory, address, into).transform_error([](DebugError error) {
            return error == DebugError::OutOfBounds ? ReadError::OutsideMemory : ReadError::NoMemory;
        });
    }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) override
    {
        return valueOf(space, index).and_then(bitsOf);
    }

    [[nodiscard]] WasmValues wasmValues(WasmSpace space, uint32_t first, uint32_t count) override
    {
        auto const wanted = std::min(count, MostWasmValues);
        if (space == WasmSpace::Global)
            return globals(first, wanted);
        auto const roots = api::RootScope { _guest->store() };
        auto const all = space == WasmSpace::Local ? locals() : operands();
        if (!all.has_value())
            return {};
        auto const behind = all->size() - std::min<std::size_t>(all->size(), first);
        auto result = WasmValues { .values = {},
                                   .end = behind > wanted ? WasmValuesEnd::More : WasmValuesEnd::Complete };
        for (auto const& value: *all | std::views::drop(first) | std::views::take(wanted))
            result.values.push_back(machineValue(value));
        return result;
    }

    [[nodiscard]] std::expected<void, WriteError> writeMemory(uint64_t address,
                                                              std::span<std::byte const> from) override
    {
        if (_waiting != nullptr)
            return std::unexpected { WriteError::NotWritable };
        return _guest->writeMemory(_instance, Memory, address, from).transform_error([](DebugError error) {
            return error == DebugError::OutOfBounds ? WriteError::OutsideMemory : WriteError::NoMemory;
        });
    }

    [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace space,
                                                            uint32_t index,
                                                            WasmBits const& value) override
    {
        if (space == WasmSpace::Operand || _waiting != nullptr)
            return std::unexpected { WriteError::NotWritable };
        auto const old = valueOf(space, index);
        if (!old.has_value())
            return std::unexpected { WriteError::NoSuchValue };
        return valueLike(*old, value).and_then([&](api::Value const& changed) {
            // It has the type of what is there: a constant global alone refuses it.
            return (space == WasmSpace::Local ? _guest->setLocal(_frame, index, changed)
                                              : _guest->setGlobal(_instance, index, changed))
                .transform_error([](DebugError /*error*/) { return WriteError::NotWritable; });
        });
    }

    [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t tableIndex) override
    {
        return _functions->at(_instance, tableIndex);
    }

  private:
    using Values = std::expected<std::vector<debug::DebugValue>, DebugError>;

    [[nodiscard]] Values locals()
    {
        return _waiting != nullptr ? _waiting->locals(_frame) : _guest->locals(_frame);
    }

    [[nodiscard]] Values operands()
    {
        return _waiting != nullptr ? _waiting->operands(_frame) : _guest->operands(_frame);
    }

    /// As wasmValues(), of the instance's globals.
    [[nodiscard]] WasmValues globals(uint32_t first, uint32_t wanted)
    {
        auto result = WasmValues { .values = {}, .end = WasmValuesEnd::More };
        // One more than is wanted, which tells whether there are more.
        for (auto const index: std::views::iota(uint64_t { first }, uint64_t { first } + wanted + 1))
        {
            auto const roots = api::RootScope { _guest->store() };
            auto const value = index <= std::numeric_limits<uint32_t>::max()
                                   ? _guest->global(_instance, static_cast<uint32_t>(index))
                                   : std::unexpected { DebugError::NoSuchEntity };
            if (!value.has_value())
            {
                result.end = value.error() == DebugError::NoSuchEntity ? WasmValuesEnd::Complete
                                                                       : WasmValuesEnd::NotReadable;
                break;
            }
            if (result.values.size() < wanted)
                result.values.push_back(machineValue(*value));
        }
        return result;
    }

    /// A local or a global.
    /// @return Its value, whose handle, if it is one, has ended; nothing where there is none, for an operand
    ///         (see PausedGuestStack), and for an exception.
    [[nodiscard]] std::optional<api::Value> valueOf(WasmSpace space, uint32_t index)
    {
        // Reading a frame makes a handle for each object it holds: none is left behind.
        auto const roots = api::RootScope { _guest->store() };
        auto const plain = [](debug::DebugValue const& value) {
            auto const* const held = std::get_if<api::Value>(&value);
            return held != nullptr ? std::optional { *held } : std::nullopt;
        };
        switch (space)
        {
            case WasmSpace::Local: {
                auto const all = locals();
                return all.has_value() && index < all->size() ? plain((*all)[index]) : std::nullopt;
            }
            case WasmSpace::Global: {
                auto const global = _guest->global(_instance, index);
                return global.has_value() ? plain(*global) : std::nullopt;
            }
            case WasmSpace::Operand: break;
        }
        return std::nullopt;
    }

    debug::PausedGuest* _guest;
    debug::SuspendedStack const* _waiting;
    Functions* _functions;
    uint32_t _frame;
    uint32_t _instance;
};

PausedGuestStack::PausedGuestStack(debug::PausedGuest& guest, api::Module const& module):
    _guest { &guest }, _module { module }, _functions { std::make_unique<Functions>(guest, module) }
{
}

PausedGuestStack::PausedGuestStack(debug::PausedGuest& guest,
                                   debug::SuspendedStack const& waiting,
                                   api::Module const& module):
    _guest { &guest },
    _waiting { &waiting },
    _module { module },
    _functions { std::make_unique<Functions>(guest, module) }
{
}

PausedGuestStack::PausedGuestStack(debug::SuspendedStack const& waiting, api::Module const& module):
    _guest { nullptr }, _waiting { &waiting }, _module { module }
{
}

PausedGuestStack::~PausedGuestStack() = default;

bool PausedGuestStack::isOfModule(debug::FrameInfo const& frame) const
{
    auto const* const module = _waiting != nullptr ? _waiting->moduleOf(frame) : _guest->moduleOf(frame);
    return module != nullptr && module->code() == _module.code();
}

std::span<debug::FrameInfo const> PausedGuestStack::frames() const noexcept
{
    return _waiting != nullptr ? _waiting->frames() : _guest->frames();
}

uint32_t PausedGuestStack::count() const
{
    return static_cast<uint32_t>(frames().size());
}

std::optional<debug::CodeLocation> PausedGuestStack::locationOf(uint32_t frame) const
{
    if (frame >= count())
        return std::nullopt;
    auto const& info = frames()[frame];
    if (info.kind == debug::FrameKind::Host || !isOfModule(info))
        return std::nullopt;
    return info.location;
}

IGuest& PausedGuestStack::guest(uint32_t frame)
{
    Require(locationOf(frame).has_value());
    if (_guest == nullptr)
    {
        static auto nothing = NothingToRead {};
        return nothing;
    }
    auto& found = _frames[frame];
    if (found == nullptr)
        found = std::make_unique<Frame>(*_guest, _waiting, *_functions, frame, frames()[frame].instance);
    return *found;
}

} // namespace isoline::symbols
