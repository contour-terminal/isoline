/* SPDX-License-Identifier: Apache-2.0 */
/* Instances as a C program sees them, through the shared library: imports bound by position, every way a
 * binding is refused named as an error with its import's index, a start function's trap reported as a trap,
 * every export in order (a tag among them), wasm.h's refusals as traps, and a store's own limits applied. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <isoline/c/isoline.h>

#define C_TEST_SUITE "instance"
#define C_TEST_BIND_CASES(X) \
    X(positionalImports)     \
    X(importCountMismatch)   \
    X(incompatibleImportNamesIndex) X(foreignStoreExternRefused) X(missingImportIsUnknown)
#define C_TEST_RUN_CASES(X) X(startTrapReported) X(exportsInOrderWithTag) X(wasmHFailureIsTrap)
#define C_TEST_OTHER_CASES(X)      \
    X(memoryLimitFromStoreOptions) \
    X(instanceHostInfoSharedByCopies) X(externTypesDescribeExports) X(nullArgumentsRefused)
#define C_TEST_CASES(X) C_TEST_BIND_CASES(X) C_TEST_RUN_CASES(X) C_TEST_OTHER_CASES(X)
#include "IsolineCTest.h"

/* (module (import "a" "f" (func $f)) (import "a" "m" (memory 1)) (func (export "run") call $f)) */
static uint8_t const c_test_imports[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x02, 0x0e, 0x02,
    0x01, 0x61, 0x01, 0x66, 0x00, 0x00, 0x01, 0x61, 0x01, 0x6d, 0x02, 0x00, 0x01, 0x03, 0x02, 0x01, 0x00,
    0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x01, 0x0a, 0x06, 0x01, 0x04, 0x00, 0x10, 0x00, 0x0b,
};

/* (module (func $s unreachable) (start $s)) */
static uint8_t const c_test_start[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00,
    0x03, 0x02, 0x01, 0x00, 0x08, 0x01, 0x00, 0x0a, 0x05, 0x01, 0x03, 0x00, 0x00, 0x0b,
};

/* (module (func (export "f")) (memory (export "m") 1) (global (export "g") i32 (i32.const 7))
 *         (table (export "t") 1 funcref) (tag (export "e") (param i32))) */
static uint8_t const c_test_exports[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x60, 0x00, 0x00, 0x60,
    0x01, 0x7f, 0x00, 0x03, 0x02, 0x01, 0x00, 0x04, 0x04, 0x01, 0x70, 0x00, 0x01, 0x05, 0x03,
    0x01, 0x00, 0x01, 0x0d, 0x03, 0x01, 0x00, 0x01, 0x06, 0x06, 0x01, 0x7f, 0x00, 0x41, 0x07,
    0x0b, 0x07, 0x15, 0x05, 0x01, 0x66, 0x00, 0x00, 0x01, 0x6d, 0x02, 0x00, 0x01, 0x67, 0x03,
    0x00, 0x01, 0x74, 0x01, 0x00, 0x01, 0x65, 0x04, 0x00, 0x0a, 0x04, 0x01, 0x02, 0x00, 0x0b,
};

/* (module (memory 1)) */
static uint8_t const c_test_memory[] = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00,
                                         0x00, 0x05, 0x03, 0x01, 0x00, 0x01 };

/* The code of @p error, which it deletes. */
static isoline_error_code_t c_test_code_of(isoline_error_t* error)
{
    isoline_error_code_t const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/* What a test holds: an engine, a store of it, and the externs a module of c_test_imports binds. */
struct c_test_world
{
    wasm_engine_t* engine;
    wasm_store_t* store;
    wasm_func_t* func;
    wasm_memory_t* memory;
};

static wasm_trap_t* c_test_nothing(wasm_val_vec_t const* args, wasm_val_vec_t* results)
{
    (void) args;
    (void) results;
    return NULL;
}

/* A world whose store is limited to @p memories memories (UINT64_MAX: the engine's). */
static int c_test_world_new(struct c_test_world* world, uint64_t memories)
{
    wasm_limits_t const limits = { 1, wasm_limits_max_default };
    wasm_functype_t* const type = wasm_functype_new_0_0();
    wasm_memorytype_t* const memoryType = wasm_memorytype_new(&limits);
    isoline_store_options_t* options = NULL;
    isoline_error_t* error = NULL;
    memset(world, 0, sizeof *world);
    world->engine = wasm_engine_new();
    error = isoline_store_options_new(&options);
    if (error == NULL && memories != UINT64_MAX)
        error = isoline_store_options_set_limit(options, ISOLINE_LIMIT_MEMORIES, memories);
    if (error == NULL)
        error = isoline_store_new(world->engine, options, &world->store);
    isoline_error_delete(error);
    isoline_store_options_delete(options);
    if (world->store != NULL)
    {
        world->func = wasm_func_new(world->store, type, c_test_nothing);
        world->memory = wasm_memory_new(world->store, memoryType);
    }
    wasm_functype_delete(type);
    wasm_memorytype_delete(memoryType);
    return world->store != NULL && world->func != NULL && (world->memory != NULL || memories == 0);
}

static void c_test_world_delete(struct c_test_world* world)
{
    wasm_memory_delete(world->memory);
    wasm_func_delete(world->func);
    wasm_store_delete(world->store);
    wasm_engine_delete(world->engine);
}

/* A module of @p bytes, loaded with @p engine; NULL when it is refused. */
static wasm_module_t* c_test_module(wasm_engine_t* engine, uint8_t const* bytes, size_t size)
{
    wasm_module_t* module = NULL;
    isoline_error_delete(isoline_module_new(engine, bytes, size, &module));
    return module;
}

ISOLINE_TEST_CASE(positionalImports)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_trap_t* trap = NULL;
    wasm_extern_t const* imports[2];
    wasm_extern_vec_t exports;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_imports, sizeof c_test_imports);
    REQUIRE(module != NULL);
    imports[0] = wasm_func_as_extern(world.func);
    imports[1] = wasm_memory_as_extern(world.memory);
    CHECK(isoline_instance_new(world.store, module, imports, 2, &instance, &trap) == NULL);
    CHECK(trap == NULL);
    REQUIRE(instance != NULL);
    wasm_instance_exports(instance, &exports);
    CHECK(exports.size == 1);
    CHECK(exports.size == 1 && wasm_extern_kind(exports.data[0]) == WASM_EXTERN_FUNC);
    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(importCountMismatch)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_trap_t* trap = NULL;
    wasm_extern_t const* imports[1];
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_imports, sizeof c_test_imports);
    REQUIRE(module != NULL);
    imports[0] = wasm_func_as_extern(world.func);
    CHECK(c_test_code_of(isoline_instance_new(world.store, module, imports, 1, &instance, &trap))
          == ISOLINE_ERROR_IMPORT_COUNT_MISMATCH);
    CHECK(instance == NULL && trap == NULL);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(incompatibleImportNamesIndex)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_trap_t* trap = NULL;
    wasm_extern_t const* imports[2];
    isoline_error_t* error = NULL;
    uint32_t index = 99;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_imports, sizeof c_test_imports);
    REQUIRE(module != NULL);
    /* A function where the memory is due. */
    imports[0] = wasm_func_as_extern(world.func);
    imports[1] = wasm_func_as_extern(world.func);
    error = isoline_instance_new(world.store, module, imports, 2, &instance, &trap);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_INCOMPATIBLE_IMPORT);
    CHECK(isoline_error_import_index(error, &index) && index == 1);
    CHECK(instance == NULL && trap == NULL);
    isoline_error_delete(error);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(foreignStoreExternRefused)
{
    struct c_test_world world;
    struct c_test_world other;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_trap_t* trap = NULL;
    wasm_extern_t const* imports[2];
    isoline_error_t* error = NULL;
    uint32_t index = 99;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    REQUIRE(c_test_world_new(&other, UINT64_MAX));
    module = c_test_module(world.engine, c_test_imports, sizeof c_test_imports);
    REQUIRE(module != NULL);
    imports[0] = wasm_func_as_extern(world.func);
    imports[1] = wasm_memory_as_extern(other.memory);
    error = isoline_instance_new(world.store, module, imports, 2, &instance, &trap);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_FOREIGN_STORE);
    CHECK(isoline_error_import_index(error, &index) && index == 1);
    isoline_error_delete(error);
    CHECK(instance == NULL);
    /* Of a deleted store, it is refused the same way. */
    wasm_store_delete(other.store);
    other.store = NULL;
    CHECK(c_test_code_of(isoline_instance_new(world.store, module, imports, 2, &instance, &trap))
          == ISOLINE_ERROR_FOREIGN_STORE);
    wasm_module_delete(module);
    c_test_world_delete(&other);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(missingImportIsUnknown)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_extern_t const* imports[2];
    isoline_error_t* error = NULL;
    uint32_t index = 99;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_imports, sizeof c_test_imports);
    REQUIRE(module != NULL);
    imports[0] = NULL;
    imports[1] = wasm_memory_as_extern(world.memory);
    error = isoline_instance_new(world.store, module, imports, 2, &instance, NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_UNKNOWN_IMPORT);
    CHECK(isoline_error_import_index(error, &index) && index == 0);
    isoline_error_delete(error);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(startTrapReported)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_trap_t* trap = NULL;
    wasm_message_t message;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_start, sizeof c_test_start);
    REQUIRE(module != NULL);
    CHECK(isoline_instance_new(world.store, module, NULL, 0, &instance, &trap) == NULL);
    CHECK(instance == NULL);
    REQUIRE(trap != NULL);
    wasm_trap_message(trap, &message);
    CHECK(message.size > 1 && message.data[message.size - 1] == '\0');
    CHECK(message.size > 1 && strstr(message.data, "unreachable") != NULL);
    wasm_byte_vec_delete(&message);
    wasm_trap_delete(trap);
    /* With no trap to take, it is an error of code CALL. */
    CHECK(c_test_code_of(isoline_instance_new(world.store, module, NULL, 0, &instance, NULL))
          == ISOLINE_ERROR_CALL);
    /* wasm.h's form reports it as its trap. */
    trap = NULL;
    CHECK(wasm_instance_new(world.store, module, NULL, &trap) == NULL);
    CHECK(trap != NULL);
    wasm_trap_delete(trap);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(exportsInOrderWithTag)
{
    static wasm_externkind_t const kinds[] = {
        WASM_EXTERN_FUNC, WASM_EXTERN_MEMORY, WASM_EXTERN_GLOBAL, WASM_EXTERN_TABLE, WASM_EXTERN_TAG,
    };
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_extern_vec_t exports;
    isoline_tag_t* tag = NULL;
    wasm_tagtype_t* tagType = NULL;
    size_t index = 0;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_exports, sizeof c_test_exports);
    REQUIRE(module != NULL);
    REQUIRE(isoline_instance_new(world.store, module, NULL, 0, &instance, NULL) == NULL);
    wasm_instance_exports(instance, &exports);
    REQUIRE(exports.size == 5);
    for (index = 0; index < 5; ++index)
        CHECK(wasm_extern_kind(exports.data[index]) == kinds[index]);
    CHECK(wasm_extern_as_func(exports.data[0]) != NULL);
    CHECK(wasm_extern_as_memory(exports.data[1]) != NULL);
    CHECK(wasm_extern_as_global(exports.data[2]) != NULL);
    CHECK(wasm_extern_as_table(exports.data[3]) != NULL);
    CHECK(wasm_extern_as_func(exports.data[4]) == NULL);
    CHECK(isoline_extern_as_tag(exports.data[0]) == NULL);
    tag = isoline_extern_as_tag(exports.data[4]);
    REQUIRE(tag != NULL);
    CHECK(isoline_tag_as_extern(tag) == exports.data[4]);
    tagType = isoline_tag_type(tag);
    REQUIRE(tagType != NULL);
    CHECK(wasm_functype_params(wasm_tagtype_functype(tagType))->size == 1);
    wasm_tagtype_delete(tagType);
    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(wasmHFailureIsTrap)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_trap_t* trap = NULL;
    wasm_extern_t* imports[2];
    wasm_extern_vec_t vector;
    wasm_message_t message;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_imports, sizeof c_test_imports);
    REQUIRE(module != NULL);
    imports[0] = NULL;
    imports[1] = wasm_memory_as_extern(world.memory);
    vector.size = 2;
    vector.data = imports;
    CHECK(wasm_instance_new(world.store, module, &vector, &trap) == NULL);
    REQUIRE(trap != NULL);
    wasm_trap_message(trap, &message);
    CHECK(message.size > 1 && strstr(message.data, "import 0") != NULL);
    CHECK(message.size > 1 && strstr(message.data, "unknown import") != NULL);
    wasm_byte_vec_delete(&message);
    wasm_trap_delete(trap);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(memoryLimitFromStoreOptions)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    isoline_error_t* error = NULL;
    isoline_limit_t limit = 0;
    REQUIRE(c_test_world_new(&world, 0));
    module = c_test_module(world.engine, c_test_memory, sizeof c_test_memory);
    REQUIRE(module != NULL);
    error = isoline_instance_new(world.store, module, NULL, 0, &instance, NULL);
    CHECK(isoline_error_code(error) == ISOLINE_ERROR_LIMIT_EXCEEDED);
    CHECK(isoline_error_limit(error, &limit) && limit == ISOLINE_LIMIT_MEMORIES);
    CHECK(instance == NULL);
    isoline_error_delete(error);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(instanceHostInfoSharedByCopies)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_instance_t* copy = NULL;
    wasm_instance_t* other = NULL;
    int info = 0;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_exports, sizeof c_test_exports);
    REQUIRE(module != NULL);
    REQUIRE(isoline_instance_new(world.store, module, NULL, 0, &instance, NULL) == NULL);
    REQUIRE(isoline_instance_new(world.store, module, NULL, 0, &other, NULL) == NULL);
    wasm_instance_set_host_info(instance, &info);
    copy = wasm_instance_copy(instance);
    REQUIRE(copy != NULL);
    CHECK(wasm_instance_get_host_info(copy) == &info);
    CHECK(wasm_instance_same(instance, copy));
    CHECK(!wasm_instance_same(instance, other));
    CHECK(wasm_instance_get_host_info(other) == NULL);
    wasm_instance_delete(copy);
    wasm_instance_delete(other);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(externTypesDescribeExports)
{
    struct c_test_world world;
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    wasm_extern_vec_t exports;
    wasm_externtype_t* type = NULL;
    REQUIRE(c_test_world_new(&world, UINT64_MAX));
    module = c_test_module(world.engine, c_test_exports, sizeof c_test_exports);
    REQUIRE(module != NULL);
    REQUIRE(isoline_instance_new(world.store, module, NULL, 0, &instance, NULL) == NULL);
    wasm_instance_exports(instance, &exports);
    REQUIRE(exports.size == 5);
    type = wasm_extern_type(exports.data[2]);
    REQUIRE(type != NULL);
    CHECK(wasm_externtype_kind(type) == WASM_EXTERN_GLOBAL);
    CHECK(wasm_valtype_kind(wasm_globaltype_content(wasm_externtype_as_globaltype(type))) == WASM_I32);
    wasm_externtype_delete(type);
    type = wasm_extern_type(exports.data[3]);
    REQUIRE(type != NULL);
    CHECK(wasm_tabletype_limits(wasm_externtype_as_tabletype(type))->min == 1);
    wasm_externtype_delete(type);
    /* Once the store is deleted, the exports are refused. */
    wasm_store_delete(world.store);
    world.store = NULL;
    CHECK(wasm_extern_type(exports.data[0]) == NULL);
    CHECK(wasm_extern_get_host_info(exports.data[0]) == NULL);
    wasm_extern_vec_delete(&exports);
    wasm_instance_exports(instance, &exports);
    CHECK(exports.size == 0);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    c_test_world_delete(&world);
}

ISOLINE_TEST_CASE(nullArgumentsRefused)
{
    wasm_instance_t* instance = NULL;
    wasm_extern_vec_t exports;
    CHECK(c_test_code_of(isoline_instance_new(NULL, NULL, NULL, 0, &instance, NULL))
          == ISOLINE_ERROR_INVALID_ARGUMENT);
    CHECK(wasm_instance_new(NULL, NULL, NULL, NULL) == NULL);
    CHECK(wasm_extern_kind(NULL) == ISOLINE_EXTERNKIND_INVALID);
    CHECK(wasm_extern_type(NULL) == NULL);
    CHECK(wasm_extern_as_func(NULL) == NULL);
    CHECK(isoline_extern_as_tag(NULL) == NULL);
    CHECK(isoline_tag_type(NULL) == NULL);
    CHECK(!isoline_error_import_index(NULL, NULL));
    wasm_instance_exports(NULL, &exports);
    CHECK(exports.size == 0 && exports.data == NULL);
    wasm_instance_delete(NULL);
    wasm_extern_delete(NULL);
    isoline_tag_delete(NULL);
    CHECK(instance == NULL);
}

int main(int argc, char** argv)
{
    return c_test_run_all(argc, argv);
}
