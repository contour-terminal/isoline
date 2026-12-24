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
    Reader* reader = nullptr;
    int depth = 0;
    int operations = 0;

    World() = default;
    World(World const&) = delete;
    World& operator=(World const&) = delete;
    ~World()
    {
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

// clang-format off
/// The operations, one row per family of C entry; the input's next byte picks one.
inline constexpr auto CApiOperationRows = std::to_array<Operation>({
    { "engine", [](World& world) {
        auto& reader = *world.reader;
        auto* options = static_cast<isoline_engine_options_t*>(nullptr);
        if (isoline_engine_options_new(&options) != nullptr)
            return;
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
        if (isoline_store_options_new(&options) != nullptr)
            return;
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
            if (isoline_engine_options_new(&options) != nullptr)
                return;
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
