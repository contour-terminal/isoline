// SPDX-License-Identifier: Apache-2.0
//
// The operations of isoline_c_api_sequence_fuzzer (CApiSequenceFuzzer.cpp): one row per family of C entry,
// each a name and what it does with the handles a script has made so far, its arguments chosen by the input's
// next bytes among hostile ones. Adding an entry point to the fuzzer is adding a row.
//
// The script never does what the C API leaves undefined (docs/c-api.md): a handle is used until its own
// _delete() and never after, and a borrowed pointer only within its window. Everything else is fair: a handle
// of a deleted store, another store's value, NULL, a size that lies.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/c/isoline.h>

namespace isoline::fuzz::capi
{

/// The input, read a byte at a time; past its end every read is 0.
class Reader
{
  public:
    explicit Reader(std::span<std::byte const> input) noexcept: _input { input } {}

    [[nodiscard]] auto byte() noexcept -> uint8_t
    {
        if (_position >= _input.size())
            return 0;
        return static_cast<uint8_t>(_input[_position++]);
    }
    [[nodiscard]] auto u64() noexcept -> uint64_t
    {
        auto value = uint64_t { 0 };
        for ([[maybe_unused]] auto const index: std::views::iota(0, 8))
            value = (value << 8U) | byte();
        return value;
    }
    [[nodiscard]] auto exhausted() const noexcept -> bool { return _position >= _input.size(); }

    /// A size: a small one mostly, else one that lies (2^40, SIZE_MAX, or any).
    [[nodiscard]] auto size(std::size_t real) noexcept -> std::size_t
    {
        switch (byte() % 8)
        {
            case 0: return std::size_t { 1 } << 40U;
            case 1: return SIZE_MAX;
            case 2: return static_cast<std::size_t>(u64());
            case 3: return real + 1;
            default: return real;
        }
    }

  private:
    std::span<std::byte const> _input;
    std::size_t _position = 0;
};

/// A count the input chooses for @p real elements in an array of @p capacity: the truth, or a lie the C API
/// must refuse before it reads past the elements (2^32 and more; no function or module has that many). A
/// small lie is told only within the array, which then holds zeroed elements: reading them is no fault of the
/// library's.
[[nodiscard]] inline auto countOf(Reader& reader, std::size_t real, std::size_t capacity) noexcept
    -> std::size_t
{
    auto const count = reader.size(real);
    if (count > capacity && count < (std::size_t { 1 } << 32U))
        return std::min(real, capacity);
    return count;
}

/// (module (import "a" "f" (func)) (func (export "f")) (memory (export "m") 1 2) (global (export "g") (mut
/// i32)
///         (i32.const 7)) (table (export "t") 2 funcref) (tag (export "e") (param i32))
///         (func (export "run") call 0))
inline constexpr auto ImporterModule = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x60, 0x00, 0x00, 0x60, 0x01, 0x7f,
    0x00, 0x02, 0x07, 0x01, 0x01, 0x61, 0x01, 0x66, 0x00, 0x00, 0x03, 0x03, 0x02, 0x00, 0x00, 0x04, 0x04,
    0x01, 0x70, 0x00, 0x02, 0x05, 0x04, 0x01, 0x01, 0x01, 0x02, 0x0d, 0x03, 0x01, 0x00, 0x01, 0x06, 0x06,
    0x01, 0x7f, 0x01, 0x41, 0x07, 0x0b, 0x07, 0x1b, 0x06, 0x01, 0x66, 0x00, 0x01, 0x01, 0x6d, 0x02, 0x00,
    0x01, 0x67, 0x03, 0x00, 0x01, 0x74, 0x01, 0x00, 0x01, 0x65, 0x04, 0x00, 0x03, 0x72, 0x75, 0x6e, 0x00,
    0x02, 0x0a, 0x09, 0x02, 0x02, 0x00, 0x0b, 0x04, 0x00, 0x10, 0x00, 0x0b,
});

/// (module (func (export "add") (param i32 i32) (result i32) local.get 0 local.get 1 i32.add))
inline constexpr auto AddModule = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x07, 0x01, 0x60, 0x02, 0x7f,
    0x7f, 0x01, 0x7f, 0x03, 0x02, 0x01, 0x00, 0x07, 0x07, 0x01, 0x03, 0x61, 0x64, 0x64,
    0x00, 0x00, 0x0a, 0x09, 0x01, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b,
});

/// The modules a script loads, by index; the last is the input's own next bytes.
inline constexpr auto Modules = std::to_array<std::span<uint8_t const>>({ ImporterModule, AddModule });

/// tests/c/data/components/hello.wat (P17b): exports hello: func() -> string.
inline constexpr auto HelloComponent = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x0d, 0x00, 0x01, 0x00, 0x01, 0x5f, 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f, 0x03, 0x02, 0x01, 0x00, 0x05, 0x03, 0x01, 0x00, 0x01,
    0x07, 0x0f, 0x02, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00, 0x05, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x00, 0x00,
    0x0a, 0x14, 0x01, 0x12, 0x00, 0x41, 0x00, 0x41, 0x10, 0x36, 0x02, 0x00, 0x41, 0x04, 0x41, 0x0d, 0x36,
    0x02, 0x00, 0x41, 0x00, 0x0b, 0x0b, 0x13, 0x01, 0x00, 0x41, 0x10, 0x0b, 0x0d, 0x48, 0x65, 0x6c, 0x6c,
    0x6f, 0x2c, 0x20, 0x57, 0x6f, 0x72, 0x6c, 0x64, 0x21, 0x00, 0x09, 0x04, 0x6e, 0x61, 0x6d, 0x65, 0x00,
    0x02, 0x01, 0x4d, 0x02, 0x04, 0x01, 0x00, 0x00, 0x00, 0x07, 0x05, 0x01, 0x40, 0x00, 0x00, 0x73, 0x06,
    0x13, 0x02, 0x00, 0x00, 0x01, 0x00, 0x05, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x00, 0x02, 0x01, 0x00, 0x03,
    0x6d, 0x65, 0x6d, 0x08, 0x08, 0x01, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0x00, 0x0b, 0x0b, 0x01, 0x00,
    0x05, 0x68, 0x65, 0x6c, 0x6c, 0x6f, 0x01, 0x00, 0x00, 0x00, 0x1f, 0x0e, 0x63, 0x6f, 0x6d, 0x70, 0x6f,
    0x6e, 0x65, 0x6e, 0x74, 0x2d, 0x6e, 0x61, 0x6d, 0x65, 0x01, 0x06, 0x00, 0x11, 0x01, 0x00, 0x01, 0x4d,
    0x01, 0x06, 0x00, 0x12, 0x01, 0x00, 0x01, 0x6d,
});

/// tests/c/data/components/slow.wat (P17b): imports the host's local:host/api#slow: async func(x: u32) ->
/// u32, and re-exports it.
inline constexpr auto SlowComponent = std::to_array<uint8_t>({
    0x00, 0x61, 0x73, 0x6d, 0x0d, 0x00, 0x01, 0x00, 0x07, 0x14, 0x01, 0x42, 0x02, 0x01, 0x43, 0x01,
    0x01, 0x78, 0x79, 0x00, 0x79, 0x04, 0x00, 0x04, 0x73, 0x6c, 0x6f, 0x77, 0x01, 0x00, 0x0a, 0x13,
    0x01, 0x00, 0x0e, 0x6c, 0x6f, 0x63, 0x61, 0x6c, 0x3a, 0x68, 0x6f, 0x73, 0x74, 0x2f, 0x61, 0x70,
    0x69, 0x05, 0x00, 0x06, 0x09, 0x01, 0x01, 0x00, 0x00, 0x04, 0x73, 0x6c, 0x6f, 0x77, 0x0b, 0x0a,
    0x01, 0x00, 0x04, 0x73, 0x6c, 0x6f, 0x77, 0x01, 0x00, 0x00, 0x00, 0x22, 0x0e, 0x63, 0x6f, 0x6d,
    0x70, 0x6f, 0x6e, 0x65, 0x6e, 0x74, 0x2d, 0x6e, 0x61, 0x6d, 0x65, 0x01, 0x08, 0x01, 0x01, 0x00,
    0x04, 0x73, 0x6c, 0x6f, 0x77, 0x01, 0x07, 0x05, 0x01, 0x00, 0x03, 0x61, 0x70, 0x69,
});

/// The components a script loads, by index; the last is the input's own next bytes.
inline constexpr auto Components = std::to_array<std::span<uint8_t const>>({ HelloComponent, SlowComponent });

/// The WIT of slow's host interface, and the names a script asks for, real or not.
inline constexpr auto SlowWit = std::string_view { "package local:host;\ninterface api {\n"
                                                   "  slow: async func(x: u32) -> u32;\n}\n" };
inline constexpr auto ComponentNames =
    std::to_array<std::string_view>({ "hello", "slow", "local:host/api", "" });

/// How many of each handle a script keeps at once: what bounds its memory.
inline constexpr auto MaxHandles = std::size_t { 16 };

/// How many operations a script runs, and how deep host functions nest them.
inline constexpr auto MaxOperations = 256;
inline constexpr auto MaxReentry = 2;

/// What a script has made so far. Every pointer here is the script's to delete, once.
struct World
{
    std::vector<wasm_engine_t*> engines;
    std::vector<wasm_store_t*> stores;
    std::vector<wasm_module_t*> modules;
    std::vector<wasm_instance_t*> instances;
    std::vector<wasm_extern_t*> externs;
    std::vector<wasm_ref_t*> refs;
    // P17b's component handles.
    std::vector<isoline_component_t*> components;
    std::vector<isoline_component_linker_t*> linkers;
    std::vector<isoline_component_store_t*> componentStores;
    std::vector<isoline_component_instance_t*> componentInstances;
    std::vector<isoline_component_func_t*> componentFuncs;
    std::vector<isoline_call_t*> calls;
    std::vector<isoline_host_completion_t*> completions;
    Reader* reader = nullptr;
    int depth = 0;
    int synchronousCalls = 0; ///< isoline_component_func_call()s running: their starts settle at once.
    int operations = 0;

    World() = default;
    World(World const&) = delete;
    World& operator=(World const&) = delete;
    ~World()
    {
        // Component handles: each is weak to its store, so any order is the API's.
        for (auto* const value: completions)
            isoline_host_completion_release(value);
        for (auto* const value: calls)
            isoline_call_delete(value);
        for (auto* const value: componentFuncs)
            isoline_component_func_delete(value);
        for (auto* const value: componentInstances)
            isoline_component_instance_delete(value);
        for (auto* const value: componentStores)
            isoline_component_store_delete(value);
        for (auto* const value: linkers)
            isoline_component_linker_delete(value);
        for (auto* const value: components)
            isoline_component_delete(value);
        // Handles first or stores first, as the input says: both orders are the API's.
        for (auto* const value: externs)
            wasm_extern_delete(value);
        for (auto* const value: refs)
            wasm_ref_delete(value);
        for (auto* const value: instances)
            wasm_instance_delete(value);
        for (auto* const value: stores)
            wasm_store_delete(value);
        for (auto* const value: modules)
            wasm_module_delete(value);
        for (auto* const value: engines)
            wasm_engine_delete(value);
    }
};

/// A handle of @p pool chosen by the input, or NULL (one time in eight, or when the pool is empty).
template <typename T>
[[nodiscard]] auto pick(Reader& reader, std::vector<T*> const& pool) noexcept -> T*
{
    auto const choice = reader.byte();
    if (pool.empty() || choice % 8 == 7)
        return nullptr;
    return pool[choice % pool.size()];
}

/// Removes and returns a handle of @p pool chosen by the input, for its _delete().
template <typename T>
[[nodiscard]] auto take(Reader& reader, std::vector<T*>& pool) noexcept -> T*
{
    if (pool.empty())
        return nullptr;
    auto const index = reader.byte() % pool.size();
    auto* const value = pool[index];
    pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(index));
    return value;
}

template <typename T>
void keep(std::vector<T*>& pool, T* value, void (*destroy)(T*))
{
    if (value == nullptr)
        return;
    if (pool.size() >= MaxHandles)
    {
        destroy(value);
        return;
    }
    pool.push_back(value);
}

/// A value of a kind the input chooses, a reference among the script's (another store's, a deleted store's).
inline auto valueOf(World& world) -> wasm_val_t
{
    auto value = wasm_val_t {};
    auto& reader = *world.reader;
    switch (reader.byte() % 6)
    {
        case 0:
            value.kind = WASM_I32;
            value.of.i32 = static_cast<int32_t>(reader.u64());
            break;
        case 1:
            value.kind = WASM_I64;
            value.of.i64 = static_cast<int64_t>(reader.u64());
            break;
        case 2:
            value.kind = WASM_F32;
            value.of.f32 = static_cast<float>(reader.byte());
            break;
        case 3:
            value.kind = WASM_F64;
            value.of.f64 = static_cast<double>(reader.byte());
            break;
        case 4:
            value.kind = WASM_EXTERNREF;
            value.of.ref = pick(reader, world.refs);
            break;
        default:
            value.kind = WASM_FUNCREF;
            value.of.ref = pick(reader, world.refs);
            break;
    }
    return value;
}

/// The same, as an isoline_val_t, its reserved bytes nonzero one time in four.
inline auto isolineValueOf(World& world) -> isoline_val_t
{
    auto const plain = valueOf(world);
    auto value = isoline_val_t {};
    value.kind = plain.kind;
    std::memcpy(&value.of, &plain.of, sizeof plain.of);
    if (world.reader->byte() % 4 == 0)
        value.reserved[world.reader->byte() % sizeof value.reserved] = 1;
    return value;
}

void runOperation(World& world);

/// A host function's callback: it runs operations on its own store, inside the call (re-entry, D7).
inline auto reenter(void* env, wasm_val_vec_t const* /*arguments*/, wasm_val_vec_t* /*results*/)
    -> wasm_trap_t*
{
    auto& world = *static_cast<World*>(env);
    if (world.depth >= MaxReentry)
        return nullptr;
    ++world.depth;
    for ([[maybe_unused]] auto const index: std::views::iota(0, static_cast<int>(world.reader->byte() % 4)))
        runOperation(world);
    --world.depth;
    return nullptr;
}

/// A host function that ends its call with a trap.
inline auto trapping(void* env, wasm_val_vec_t const* /*arguments*/, wasm_val_vec_t* /*results*/)
    -> wasm_trap_t*
{
    auto& world = *static_cast<World*>(env);
    auto* const store = pick(*world.reader, world.stores);
    if (store == nullptr)
        return nullptr;
    auto message = wasm_message_t {};
    wasm_name_new_from_string_nt(&message, "trapped");
    auto* const trap = wasm_trap_new(store, &message);
    wasm_byte_vec_delete(&message);
    return trap;
}

/// One row: a family of C entry, and what a script does with it.
struct Operation
{
    std::string_view name;
    void (*run)(World& world);
};

inline void callFunc(World& world, wasm_func_t const* func)
{
    auto& reader = *world.reader;
    auto arguments = std::array<wasm_val_t, 4> {};
    auto const count = std::size_t { reader.byte() % 5U };
    for (auto& argument: std::span { arguments }.first(std::min<std::size_t>(count, arguments.size())))
        argument = valueOf(world);
    auto results = std::array<wasm_val_t, 2> {};
    auto argumentVector = wasm_val_vec_t { countOf(reader, count, arguments.size()), arguments.data() };
    auto resultVector =
        wasm_val_vec_t { countOf(reader, reader.byte() % 3U, results.size()), results.data() };
    wasm_trap_delete(wasm_func_call(func, &argumentVector, &resultVector));
    if (resultVector.size <= results.size())
        for (auto& result: std::span { results }.first(resultVector.size))
            wasm_val_delete(&result);
}

inline void isolineCallFunc(World& world, wasm_func_t const* func)
{
    auto& reader = *world.reader;
    auto arguments = std::array<isoline_val_t, 4> {};
    auto const count = std::size_t { reader.byte() % 5U };
    for (auto& argument: std::span { arguments }.first(std::min<std::size_t>(count, arguments.size())))
        argument = isolineValueOf(world);
    auto results = std::array<isoline_val_t, 2> {};
    auto* trap = static_cast<wasm_trap_t*>(nullptr);
    isoline_error_delete(isoline_func_call(func,
                                           arguments.data(),
                                           countOf(reader, count, arguments.size()),
                                           results.data(),
                                           reader.byte() % 3U,
                                           &trap));
    wasm_trap_delete(trap);
    for (auto& result: results)
        isoline_val_delete(&result);
}

/// Runs up to three operations from inside a component store's callback (re-entry, the P17b table).
inline void reenterComponent(World& world)
{
    if (world.depth >= MaxReentry)
        return;
    ++world.depth;
    for ([[maybe_unused]] auto const index: std::views::iota(0, static_cast<int>(world.reader->byte() % 4)))
        runOperation(world);
    --world.depth;
}

/// A result producer: re-enters, then builds a scalar the input chooses (one past u32 is refused).
inline auto ISOLINE_CALL produceResult(void* context, isoline_component_value_builder_t* results)
    -> isoline_error_t*
{
    auto& world = *static_cast<World*>(context);
    reenterComponent(world);
    return isoline_component_value_builder_scalar(results,
                                                  world.reader->byte() % 2 == 0 ? 42 : world.reader->u64());
}

/// slow's start: re-enters, then keeps the completion, settles it at once, or lets it go unsettled. Inside a
/// synchronous call it settles at once: a call the host may still settle would park that call's loop for good
/// (as it should: the host could settle it from another thread), and the script must never wait.
inline void ISOLINE_CALL startSlow(void* context,
                                   isoline_component_caller_t* /*caller*/,
                                   isoline_component_values_t const* /*arguments*/,
                                   isoline_host_completion_t* completion)
{
    auto& world = *static_cast<World*>(context);
    reenterComponent(world);
    auto const choice = world.reader->byte() % 4;
    switch (world.synchronousCalls > 0 ? 1 + (choice % 2) : choice)
    {
        case 0: keep(world.completions, completion, &isoline_host_completion_release); return;
        case 1:
            isoline_error_delete(isoline_host_completion_resolve(completion, produceResult, &world, nullptr));
            break;
        case 2: isoline_error_delete(isoline_host_completion_fail(completion, world.reader->byte())); break;
        default: break;
    }
    isoline_host_completion_release(completion);
}

/// A store's wake callback: any thread, it never calls in.
inline void ISOLINE_CALL wakeNothing(void* /*context*/)
{
}

/// Builds arguments for @p func as the input says: half the time the right ones of hello or slow (none, or
/// one small u32), else a few steps of any kind, right or not; then finish.
inline auto componentArguments(World& world, isoline_component_func_t const* func)
    -> isoline_component_values_t*
{
    auto& reader = *world.reader;
    auto* values = static_cast<isoline_component_values_t*>(nullptr);
    auto* builder = static_cast<isoline_component_value_builder_t*>(nullptr);
    if (reader.byte() % 2 == 0)
    {
        for (auto const count: { 0, 1 })
        {
            if (auto* const error = isoline_component_func_arguments(func, &builder); error != nullptr)
            {
                isoline_error_delete(error);
                return nullptr;
            }
            if (count == 1)
                isoline_error_delete(isoline_component_value_builder_scalar(builder, reader.byte()));
            auto* const refused = isoline_component_value_builder_finish(builder, &values);
            isoline_error_delete(refused);
            isoline_component_value_builder_delete(builder);
            if (refused == nullptr)
                return values;
        }
        return nullptr;
    }
    if (auto* const error = isoline_component_func_arguments(func, &builder); error != nullptr)
    {
        isoline_error_delete(error);
        return nullptr;
    }
    for ([[maybe_unused]] auto const index: std::views::iota(0, static_cast<int>(reader.byte() % 4)))
        switch (reader.byte() % 4)
        {
            case 0:
                isoline_error_delete(isoline_component_value_builder_scalar(
                    builder, reader.byte() % 2 == 0 ? reader.byte() : reader.u64()));
                break;
            case 1:
                isoline_error_delete(
                    isoline_component_value_builder_string(builder, "ab", reader.byte() % 3));
                break;
            case 2:
                isoline_error_delete(
                    isoline_component_value_builder_begin(builder, static_cast<uint32_t>(reader.u64())));
                break;
            default: isoline_error_delete(isoline_component_value_builder_end(builder)); break;
        }
    isoline_error_delete(isoline_component_value_builder_finish(builder, &values));
    isoline_component_value_builder_delete(builder);
    return values;
}

/// Reads the first root of @p values as a reader would, whatever it holds.
inline void readValues(isoline_component_values_t const* values)
{
    auto root = isoline_component_value_t {};
    if (auto* const error = isoline_component_values_root(values, 0, &root); error != nullptr)
    {
        isoline_error_delete(error);
        return;
    }
    static_cast<void>(isoline_component_value_kind(values, root));
    static_cast<void>(isoline_component_value_scalar_bits(values, root));
    auto text = wasm_byte_vec_t {};
    if (auto* const error = isoline_component_value_string_utf8(values, root, &text); error != nullptr)
        isoline_error_delete(error);
    else
        wasm_byte_vec_delete(&text);
}

// clang-format off
/// The operations, one row per family of C entry; the input's next byte picks one.
inline constexpr auto CApiOperationRows = std::to_array<Operation>({
    { "engine", [](World& world) {
        auto& reader = *world.reader;
        auto* options = static_cast<isoline_engine_options_t*>(nullptr);
        if (auto* const error = isoline_engine_options_new(&options); error != nullptr)
        {
            isoline_error_delete(error);
            return;
        }
        // Keys known or not, values in range or not: an unknown key is UNKNOWN_OPTION, never a precondition.
        // A known key's value stays below 16 Mi, so that no store the script makes may hold gigabytes.
        auto const limit = isoline_limit_t { reader.byte() };
        auto const value = limit <= ISOLINE_LIMIT_FOREIGN_OBJECTS ? reader.u64() % (uint64_t { 1 } << 24U) : reader.u64();
        isoline_error_delete(isoline_engine_options_set_limit(options, limit, value));
        isoline_error_delete(isoline_engine_options_set_feature(options, reader.byte(), reader.byte()));
        isoline_error_delete(isoline_engine_options_set_engine(options, reader.byte() % 5U));
        isoline_error_delete(isoline_engine_options_set_module_byte_limit(options, reader.u64()));
        auto* engine = static_cast<wasm_engine_t*>(nullptr);
        isoline_error_delete(isoline_engine_new(options, &engine));
        isoline_engine_options_delete(options);
        keep(world.engines, engine, &wasm_engine_delete);
    } },
    { "store", [](World& world) {
        auto& reader = *world.reader;
        auto* options = static_cast<isoline_store_options_t*>(nullptr);
        if (auto* const error = isoline_store_options_new(&options); error != nullptr)
        {
            isoline_error_delete(error);
            return;
        }
        isoline_error_delete(isoline_store_options_set_limit(options, reader.byte(), reader.u64() % 100000U));
        auto* store = static_cast<wasm_store_t*>(nullptr);
        isoline_error_delete(isoline_store_new(pick(reader, world.engines), options, &store));
        isoline_store_options_delete(options);
        keep(world.stores, store, &wasm_store_delete);
    } },
    { "store_delete", [](World& world) {
        // Its handles stay in the pools, refused from now on; inside a host function the end is deferred.
        wasm_store_delete(take(*world.reader, world.stores));
    } },
    { "module", [](World& world) {
        auto& reader = *world.reader;
        auto const choice = reader.byte() % (Modules.size() + 1);
        auto bytes = std::array<uint8_t, 64> {};
        auto data = choice < Modules.size() ? Modules[choice] : std::span<uint8_t const> { bytes };
        if (choice == Modules.size())
            for (auto& value: bytes)
                value = reader.byte();
        auto* const store = pick(reader, world.stores);
        auto binary = wasm_byte_vec_t { reader.size(data.size()), reinterpret_cast<wasm_byte_t*>(const_cast<uint8_t*>(data.data())) };
        if (binary.size > data.size() && reader.byte() % 2 == 0)
            binary.size = data.size();
        if (binary.size > data.size())
        {
            // A lying size is refused before a byte past the data is read: by the module byte limit.
            auto* options = static_cast<isoline_engine_options_t*>(nullptr);
            if (auto* const error = isoline_engine_options_new(&options); error != nullptr)
            {
                isoline_error_delete(error);
                return;
            }
            isoline_error_delete(isoline_engine_options_set_module_byte_limit(options, data.size()));
            auto* engine = static_cast<wasm_engine_t*>(nullptr);
            isoline_error_delete(isoline_engine_new(options, &engine));
            isoline_engine_options_delete(options);
            auto* module = static_cast<wasm_module_t*>(nullptr);
            isoline_error_delete(isoline_module_new(engine, data.data(), binary.size, &module));
            wasm_module_delete(module);
            wasm_engine_delete(engine);
            return;
        }
        if (reader.byte() % 4 == 0)
        {
            static_cast<void>(wasm_module_validate(store, &binary));
            return;
        }
        keep(world.modules, wasm_module_new(store, &binary), &wasm_module_delete);
    } },
    { "instance", [](World& world) {
        auto& reader = *world.reader;
        auto imports = std::array<wasm_extern_t*, 3> {};
        auto const count = std::size_t { reader.byte() % 4U };
        for (auto& value: std::span { imports }.first(std::min(count, imports.size())))
            value = pick(reader, world.externs);
        auto* const store = pick(reader, world.stores);
        auto* const module = pick(reader, world.modules);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        if (reader.byte() % 2 == 0)
        {
            auto vector = wasm_extern_vec_t { countOf(reader, std::min(count, imports.size()), imports.size()), imports.data() };
            keep(world.instances, wasm_instance_new(store, module, &vector, &trap), &wasm_instance_delete);
        }
        else
        {
            auto* instance = static_cast<wasm_instance_t*>(nullptr);
            auto const* const* const list = const_cast<wasm_extern_t const* const*>(imports.data());
            isoline_error_delete(isoline_instance_new(store, module, list, countOf(reader, std::min(count, imports.size()), imports.size()), &instance, &trap));
            keep(world.instances, instance, &wasm_instance_delete);
        }
        wasm_trap_delete(trap);
    } },
    { "exports", [](World& world) {
        auto exports = wasm_extern_vec_t {};
        wasm_instance_exports(pick(*world.reader, world.instances), &exports);
        for (auto* const value: std::span { exports.data, exports.size })
            keep(world.externs, wasm_extern_copy(value), &wasm_extern_delete);
        wasm_extern_vec_delete(&exports);
    } },
    { "host_func", [](World& world) {
        auto& reader = *world.reader;
        auto* const type = wasm_functype_new_0_0();
        auto* const func = wasm_func_new_with_env(pick(reader, world.stores), type, reader.byte() % 2 == 0 ? &reenter : &trapping, &world, nullptr);
        wasm_functype_delete(type);
        keep(world.externs, wasm_func_as_extern(func), &wasm_extern_delete);
    } },
    { "func_call", [](World& world) {
        callFunc(world, wasm_extern_as_func(pick(*world.reader, world.externs)));
    } },
    { "isoline_func_call", [](World& world) {
        isolineCallFunc(world, wasm_extern_as_func(pick(*world.reader, world.externs)));
    } },
    { "global", [](World& world) {
        auto& reader = *world.reader;
        auto* const global = wasm_extern_as_global(pick(reader, world.externs));
        auto value = valueOf(world);
        wasm_global_set(global, &value);
        auto read = wasm_val_t {};
        wasm_global_get(global, &read);
        wasm_val_delete(&read);
        auto isolineValue = isolineValueOf(world);
        isoline_error_delete(isoline_global_set(global, &isolineValue));
        auto isolineRead = isoline_val_t {};
        if (isoline_error_t* const error = isoline_global_get(global, &isolineRead); error != nullptr)
            isoline_error_delete(error);
        else
            isoline_val_delete(&isolineRead);
    } },
    { "table", [](World& world) {
        auto& reader = *world.reader;
        auto* const table = wasm_extern_as_table(pick(reader, world.externs));
        auto const index = static_cast<wasm_table_size_t>(reader.byte() % 4U);
        wasm_ref_delete(wasm_table_get(table, index));
        static_cast<void>(wasm_table_set(table, index, pick(reader, world.refs)));
        static_cast<void>(wasm_table_grow(table, reader.byte() % 3U, pick(reader, world.refs)));
        auto previous = uint64_t { 0 };
        auto const delta = reader.byte() % 2 == 0 ? reader.u64() : uint64_t { reader.byte() };
        isoline_error_delete(isoline_table_grow(table, delta, pick(reader, world.refs), &previous));
        static_cast<void>(wasm_table_size(table));
    } },
    { "memory", [](World& world) {
        auto& reader = *world.reader;
        auto* const memory = wasm_extern_as_memory(pick(reader, world.externs));
        static_cast<void>(wasm_memory_grow(memory, reader.byte() % 3U));
        auto previous = uint64_t { 0 };
        isoline_error_delete(isoline_memory_grow(memory, reader.u64(), &previous));
        auto* const data = wasm_memory_data(memory);
        auto const size = wasm_memory_data_size(memory);
        if (data != nullptr && size > 0)
            data[reader.u64() % size] = static_cast<byte_t>(reader.byte());
        static_cast<void>(wasm_memory_size(memory));
    } },
    { "foreign", [](World& world) {
        auto& reader = *world.reader;
        auto* const store = pick(reader, world.stores);
        if (reader.byte() % 2 == 0)
        {
            keep(world.refs, wasm_foreign_as_ref(wasm_foreign_new(store)), &wasm_ref_delete);
            return;
        }
        auto* ref = static_cast<wasm_ref_t*>(nullptr);
        isoline_error_delete(isoline_ref_i31_new(store, static_cast<int32_t>(reader.u64()), &ref));
        keep(world.refs, ref, &wasm_ref_delete);
    } },
    { "ref", [](World& world) {
        auto& reader = *world.reader;
        auto* const ref = pick(reader, world.refs);
        static_cast<void>(wasm_ref_same(ref, pick(reader, world.refs)));
        keep(world.refs, wasm_ref_copy(ref), &wasm_ref_delete);
        wasm_ref_set_host_info(ref, &world);
        static_cast<void>(wasm_ref_get_host_info(ref));
    } },
    { "extern_type", [](World& world) {
        auto* const value = pick(*world.reader, world.externs);
        wasm_externtype_delete(wasm_extern_type(value));
        static_cast<void>(wasm_extern_kind(value));
    } },
    { "delete", [](World& world) {
        auto& reader = *world.reader;
        // Not inside a host function: the handle deleted could be the one whose call runs it, and a handle used
        // after its own _delete() is the caller's fault, not the library's.
        if (world.depth > 0)
            return;
        switch (reader.byte() % 4)
        {
            case 0: wasm_extern_delete(take(reader, world.externs)); break;
            case 1: wasm_ref_delete(take(reader, world.refs)); break;
            case 2: wasm_instance_delete(take(reader, world.instances)); break;
            default: wasm_module_delete(take(reader, world.modules)); break;
        }
    } },
    { "vectors", [](World& world) {
        auto& reader = *world.reader;
        static constexpr auto Letters = std::string_view { "ab" };
        auto bytes = wasm_byte_vec_t {};
        wasm_byte_vec_new(&bytes, reader.size(Letters.size()) > Letters.size() ? SIZE_MAX : Letters.size(), Letters.data());
        wasm_byte_vec_delete(&bytes);
        // A size past what a host has is refused small; one it has (gigabytes) is the caller's to ask for, and
        // is no finding: below SIZE_MAX / 2 it is capped at 1 MiB.
        auto size = reader.size(2);
        if (size > (std::size_t { 1 } << 20U) && size < SIZE_MAX / 2)
            size = std::size_t { 1 } << 20U;
        wasm_byte_vec_new_uninitialized(&bytes, size);
        wasm_byte_vec_delete(&bytes);
    } },
    // --- P17b: components, their stores' loops, async calls, host completions and WASI's options ---------------
    { "component", [](World& world) {
        auto& reader = *world.reader;
        auto const choice = reader.byte() % (Components.size() + 1);
        auto bytes = std::array<uint8_t, 64> {};
        auto data = choice < Components.size() ? Components[choice] : std::span<uint8_t const> { bytes };
        if (choice == Components.size())
            for (auto& value: bytes)
                value = reader.byte();
        // A lie of 2^32 and more is refused by the component byte cap before a byte is read; a smaller one
        // would read past the data, which is the caller's fault.
        auto size = reader.size(data.size());
        if (size > data.size() && size < (std::size_t { 1 } << 32U))
            size = data.size();
        auto* options = static_cast<isoline_component_options_t*>(nullptr);
        if (reader.byte() % 2 == 0 && isoline_component_options_new(&options) == nullptr)
            isoline_error_delete(isoline_component_options_set_feature(options, reader.byte(), reader.byte()));
        auto* component = static_cast<isoline_component_t*>(nullptr);
        isoline_error_delete(isoline_component_new(pick(reader, world.engines), options, data.data(), size, &component));
        isoline_component_options_delete(options);
        keep(world.components, component, &isoline_component_delete);
    } },
    { "component_linker", [](World& world) {
        auto& reader = *world.reader;
        auto* linker = static_cast<isoline_component_linker_t*>(nullptr);
        if (auto* const error = isoline_component_linker_new(nullptr, &linker); error != nullptr)
        {
            isoline_error_delete(error);
            return;
        }
        // slow's interface, or text the input writes; a name of it or not; bound or not.
        auto text = std::array<char, 32> {};
        for (auto& value: text)
            value = static_cast<char>(reader.byte());
        auto const wit = reader.byte() % 4 == 0 ? std::string_view { text.data(), text.size() } : SlowWit;
        auto const name = reader.byte() % 4 == 0 ? ComponentNames[reader.byte() % ComponentNames.size()] : "slow";
        auto* api = static_cast<isoline_component_interface_t*>(nullptr);
        isoline_error_delete(isoline_component_interface_new(wit.data(), wit.size(), "local:host/api", 14, &api));
        if (api != nullptr && reader.byte() % 4 != 0)
            isoline_error_delete(isoline_component_interface_bind_async_func(api, name.data(), name.size(), startSlow, &world, nullptr));
        isoline_error_delete(isoline_component_linker_define_interface(linker, api));
        isoline_component_interface_delete(api);
        keep(world.linkers, linker, &isoline_component_linker_delete);
    } },
    { "component_store", [](World& world) {
        auto& reader = *world.reader;
        auto* options = static_cast<isoline_component_store_options_t*>(nullptr);
        if (reader.byte() % 2 == 0 && isoline_component_store_options_new(&options) == nullptr)
        {
            isoline_error_delete(isoline_component_store_options_set_limit(options, reader.byte(), reader.u64() % 100000U));
            isoline_error_delete(isoline_component_store_options_set_wake_callback(options, wakeNothing, nullptr, nullptr));
        }
        auto* store = static_cast<isoline_component_store_t*>(nullptr);
        isoline_error_delete(isoline_component_store_new(pick(reader, world.engines), options, &store));
        isoline_component_store_options_delete(options);
        keep(world.componentStores, store, &isoline_component_store_delete);
    } },
    { "component_instantiate", [](World& world) {
        auto& reader = *world.reader;
        auto* instance = static_cast<isoline_component_instance_t*>(nullptr);
        isoline_error_delete(isoline_component_instantiate(pick(reader, world.componentStores),
                                                           pick(reader, world.components),
                                                           pick(reader, world.linkers),
                                                           &instance));
        keep(world.componentInstances, instance, &isoline_component_instance_delete);
    } },
    { "component_func", [](World& world) {
        auto& reader = *world.reader;
        auto const name = ComponentNames[reader.byte() % ComponentNames.size()];
        auto* func = static_cast<isoline_component_func_t*>(nullptr);
        isoline_error_delete(isoline_component_instance_func(pick(reader, world.componentInstances), name.data(), name.size(), &func));
        keep(world.componentFuncs, func, &isoline_component_func_delete);
    } },
    { "component_call", [](World& world) {
        auto& reader = *world.reader;
        // Arguments built for one function, passed to it or to another.
        auto* const builtFor = pick(reader, world.componentFuncs);
        auto* const func = reader.byte() % 4 == 0 ? pick(reader, world.componentFuncs) : builtFor;
        auto* arguments = builtFor == nullptr ? nullptr : componentArguments(world, builtFor);
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        if (reader.byte() % 2 == 0)
        {
            ++world.synchronousCalls;
            isoline_error_delete(isoline_component_func_call(func, arguments, &results, &trap));
            --world.synchronousCalls;
        }
        else
        {
            auto* call = static_cast<isoline_call_t*>(nullptr);
            isoline_error_delete(isoline_component_func_call_async(func, arguments, &call, &trap));
            keep(world.calls, call, &isoline_call_delete);
        }
        readValues(results);
        isoline_component_values_delete(results);
        isoline_component_values_delete(arguments);
        wasm_trap_delete(trap);
    } },
    { "component_loop", [](World& world) {
        auto& reader = *world.reader;
        // Never a wait: a call no completion settles would hold the script for the whole timeout.
        auto* const store = pick(reader, world.componentStores);
        if (reader.byte() % 2 == 0)
        {
            auto result = isoline_tick_result_t {};
            isoline_error_delete(isoline_component_store_tick(store, &result));
        }
        else
        {
            auto outcome = isoline_run_outcome_t {};
            isoline_error_delete(isoline_component_store_run_until(store, pick(reader, world.calls), 0, &outcome));
        }
    } },
    { "call", [](World& world) {
        auto& reader = *world.reader;
        auto* const call = pick(reader, world.calls);
        static_cast<void>(isoline_call_state(call));
        if (reader.byte() % 2 == 0)
            isoline_error_delete(isoline_call_cancel(call));
        auto* results = static_cast<isoline_component_values_t*>(nullptr);
        auto* trap = static_cast<wasm_trap_t*>(nullptr);
        isoline_error_delete(isoline_call_take_results(call, &results, &trap));
        readValues(results);
        isoline_component_values_delete(results);
        wasm_trap_delete(trap);
    } },
    { "host_completion", [](World& world) {
        auto& reader = *world.reader;
        auto* const completion = take(reader, world.completions);
        if (completion == nullptr)
            return;
        // Twice sometimes: a second settlement is refused, never a precondition.
        for ([[maybe_unused]] auto const index: std::views::iota(0, 1 + (reader.byte() % 2)))
            switch (reader.byte() % 4)
            {
                case 0: isoline_error_delete(isoline_host_completion_resolve(completion, produceResult, &world, nullptr)); break;
                case 1: isoline_error_delete(isoline_host_completion_fail(completion, reader.byte())); break;
                case 2: isoline_error_delete(isoline_host_completion_cancelled(completion)); break;
                default: isoline_host_completion_release(isoline_host_completion_copy(completion)); break;
            }
        isoline_host_completion_release(completion);
    } },
    { "component_delete", [](World& world) {
        auto& reader = *world.reader;
        // A component store may be deleted from inside its own callback (deferred to the outermost entry); the
        // other handles only outside one, as the handle whose call runs the callback could be among them.
        if (world.depth > 0)
        {
            isoline_component_store_delete(take(reader, world.componentStores));
            return;
        }
        switch (reader.byte() % 6)
        {
            case 0: isoline_component_store_delete(take(reader, world.componentStores)); break;
            case 1: isoline_component_instance_delete(take(reader, world.componentInstances)); break;
            case 2: isoline_component_func_delete(take(reader, world.componentFuncs)); break;
            case 3: isoline_call_delete(take(reader, world.calls)); break;
            case 4: isoline_component_linker_delete(take(reader, world.linkers)); break;
            default: isoline_component_delete(take(reader, world.components)); break;
        }
    } },
    { "wasi_options", [](World& world) {
        auto& reader = *world.reader;
        // Hostile text, its length true: a C string's length is the caller's to know.
        auto text = std::array<char, 16> {};
        for (auto& value: text)
            value = static_cast<char>(reader.byte());
        auto const length = std::size_t { reader.byte() % (text.size() + 1) };
        auto* grants = static_cast<isoline_wasi_grants_t*>(nullptr);
        if (isoline_wasi_grants_new(&grants) == nullptr)
        {
            isoline_error_delete(isoline_wasi_grants_add_argument(grants, text.data(), length));
            isoline_error_delete(isoline_wasi_grants_add_environment(grants, text.data(), length, text.data(), length));
            isoline_error_delete(isoline_wasi_grants_add_directory(grants, text.data(), length, text.data(), length, reader.byte()));
            isoline_error_delete(isoline_wasi_grants_set_working_directory(grants, text.data(), length));
            isoline_wasi_grants_delete(grants);
        }
        auto* options = static_cast<isoline_wasi_options_t*>(nullptr);
        if (isoline_wasi_options_new(&options) == nullptr)
        {
            isoline_error_delete(isoline_wasi_options_set_limit(options, reader.byte(), reader.u64()));
            isoline_error_delete(isoline_wasi_options_set_stdio_mode(options, reader.byte(), reader.byte()));
            isoline_error_delete(isoline_wasi_options_add_network_rule(options, reader.byte(), text.data(), length));
            isoline_error_delete(isoline_wasi_options_add_lookup(options, text.data(), length));
            isoline_error_delete(isoline_wasi_options_set_tls_trust(options, reader.byte(), text.data(), length));
            isoline_wasi_options_delete(options);
        }
    } },
});
// clang-format on

/// Runs the operation the input's next byte picks.
inline void runOperation(World& world)
{
    if (world.operations++ >= MaxOperations || world.reader->exhausted())
        return;
    CApiOperationRows[world.reader->byte() % CApiOperationRows.size()].run(world);
}

/// Runs one script: an engine and a store to start from, then the input's operations.
inline void runScript(std::span<std::byte const> input)
{
    auto reader = Reader { input };
    auto world = World {};
    world.reader = &reader;
    world.engines.push_back(wasm_engine_new());
    world.stores.push_back(wasm_store_new(world.engines.front()));
    while (!reader.exhausted() && world.operations < MaxOperations)
        runOperation(world);
}

} // namespace isoline::fuzz::capi
