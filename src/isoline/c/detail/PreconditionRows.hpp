// SPDX-License-Identifier: Apache-2.0
//
// Every precondition of the C++ code that a C caller's input could reach, and the C check that refuses the
// input first (plan P17a, Task 17). A row names a site, the C++ function whose preconditions the C layer
// establishes before calling it, the guard, the C-layer function (or functions, `a|b`) every call of the site
// passes through, and the code the guard refuses a violating input with (0: a precondition the guard keeps by
// ordering, a scope or a teardown, rather than by refusing an input).
//
// The table is derived, not reviewed: scripts/c-api-require-reach.py (CTest c-api-require-reach) walks the
// call graph of the LLVM IR of isoline_c_static and every static library it links from every exported
// function, and fails unless every path to core::detail::fail passes through a row's site, every path to a
// site through its guard, and every site is reachable (a row of RowReach::SomeLibraries only where it is
// reached at all). A teardown row (guard "*") is a destructor reached through std::shared_ptr's control
// block, one virtual call for every type it manages; its test ends every owner in every order.
// src/isoline/c/Preconditions_test.cpp (Preconditions.everyRowRefusesWithoutAbort) drives each row's
// violating input through the C API, with a fail handler that names any precondition reached.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include <isoline/c/error.h>

namespace isoline::c::detail
{

/// Which builds the scan reaches a row's site in.
enum class RowReach : uint8_t
{
    Always,        ///< Every standard library's: unreached, the row is stale.
    SomeLibraries, ///< Through a std function the scan follows under one library only: unreached is fine.
};

/// One precondition reachable from C, and the C check that refuses it first.
struct PreconditionRow
{
    std::string_view site;     ///< The C++ function, demangled without parameters or template arguments.
    std::string_view guard;    ///< The C-layer function(s) every call of the site passes through, or "*".
    isoline_error_code_t code; ///< What the guard refuses a violating input with; 0 for an ordering it keeps.
    RowReach reach = RowReach::Always; ///< Which builds the scan reaches the site in.
};

// clang-format off
/// The table, grouped by what the C layer checks.
inline constexpr auto PreconditionRows = std::to_array<PreconditionRow>({
    // Engines: options are checked before an engine is chosen or made (UNMET_FEATURE_PREREQUISITE).
    { .site = "isoline::api::Engine::Engine", .guard = "isoline::c::detail::makeEngineState", .code = ISOLINE_ERROR_UNMET_FEATURE_PREREQUISITE },
    { .site = "isoline::api::Engine::prepareThread", .guard = "isoline_engine_prepare_thread::$_0::operator()|isoline_component_func_call::$_0::operator()|isoline_component_instantiate::$_0::operator()|isoline_component_func_call_async::$_0::operator()|isoline_call_cancel::$_0::operator()|(anonymous namespace)::enterLoop|(anonymous namespace)::enterHost", .code = 0 },
    { .site = "isoline::api::EngineChoice::~EngineChoice", .guard = "isoline::c::detail::(anonymous namespace)::chooseConfig", .code = 0 },
    { .site = "isoline::api::EngineChoiceRequest::~EngineChoiceRequest", .guard = "isoline::c::detail::(anonymous namespace)::chooseConfig", .code = 0 },
    { .site = "isoline::api::EngineConfig::~EngineConfig", .guard = "isoline::c::detail::(anonymous namespace)::ChosenConfig::~ChosenConfig|isoline::c::detail::(anonymous namespace)::chooseConfig|isoline::c::detail::makeEngineState", .code = 0 },
    { .site = "isoline::api::bestExecutionEngine", .guard = "isoline::c::detail::requestOf", .code = 0 },
    { .site = "isoline::api::chooseEngine", .guard = "isoline::c::detail::(anonymous namespace)::chooseConfig", .code = ISOLINE_ERROR_UNMET_FEATURE_PREREQUISITE },
    // Modules: their size is checked before a byte is decoded; a validation error is described from its row.
    { .site = "isoline::api::Engine::load", .guard = "isoline::c::detail::loadModule", .code = ISOLINE_ERROR_MODULE_TOO_LARGE },
    { .site = "isoline::validate::specMessage", .guard = "isoline::api::describe(std::variant const&)::$_3::operator()|isoline::c::detail::ErrorRow::report", .code = ISOLINE_ERROR_VALIDATION },
    // Stores: made through api::Store::create(), which refuses as a value what the constructor would Require.
    { .site = "isoline::api::Engine::defaultMemoryAllocator", .guard = "isoline::c::detail::StoreContext::create|isoline::c::detail::ComponentStoreContext::create", .code = 0 },
    { .site = "isoline::api::Store::create", .guard = "isoline::c::detail::StoreContext::create", .code = 0 },
    // Definitions: refused while a call into the store runs (D7), so no store vector grows under an activation.
    { .site = "isoline::api::Store::define", .guard = "isoline::c::detail::defineCallback", .code = ISOLINE_ERROR_REENTRANT_CALL },
    { .site = "isoline::api::Store::defineGlobal", .guard = "isoline::c::detail::newGlobal", .code = ISOLINE_ERROR_REENTRANT_CALL },
    { .site = "isoline::api::Store::defineMemory", .guard = "wasm_memory_new::$_0::operator()", .code = ISOLINE_ERROR_REENTRANT_CALL },
    { .site = "isoline::api::Store::defineTable", .guard = "isoline::c::detail::newTable", .code = ISOLINE_ERROR_REENTRANT_CALL },
    { .site = "isoline::api::Store::instantiateByPosition", .guard = "isoline_instance_new::$_0::operator()", .code = ISOLINE_ERROR_REENTRANT_CALL },
    // Store-bound handles: each entry locks its store first, so a handle of a deleted store is refused.
    { .site = "isoline::api::Function::type", .guard = "(anonymous namespace)::typeOf|(anonymous namespace)::typeOf(wasm_extern_t const&)::Visitor::operator()|isoline::c::detail::callFunction", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Instance::exportAt", .guard = "wasm_instance_exports::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::call", .guard = "isoline::c::detail::callFunction", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::function", .guard = "isoline::c::detail::toCRef", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::globalType", .guard = "(anonymous namespace)::typeOf(wasm_extern_t const&)::Visitor::operator()|isoline::c::detail::getGlobal|isoline::c::detail::setGlobal", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::globalValue", .guard = "isoline::c::detail::getGlobal", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::growMemory", .guard = "isoline_memory_grow::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::growTable", .guard = "isoline::c::detail::growTable", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::memorySize", .guard = "isoline::c::detail::memoryPages|wasm_memory_data_size::$_0::operator()|wasm_memory_size::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::memoryType", .guard = "(anonymous namespace)::typeOf(wasm_extern_t const&)::Visitor::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Tag::type", .guard = "(anonymous namespace)::typeOf(wasm_extern_t const&)::Visitor::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::memoryView", .guard = "wasm_memory_data::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::own", .guard = "isoline::c::detail::HeldReference::make|isoline::c::detail::(anonymous namespace)::rootPayload", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::sameReference", .guard = "isoline::c::detail::HeldReference::isSame", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::setGlobal", .guard = "isoline::c::detail::setGlobal", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::tableGet", .guard = "wasm_table_get::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::tableSet", .guard = "wasm_table_set::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::tableSize", .guard = "isoline::c::detail::tableSize", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::api::Store::tableType", .guard = "(anonymous namespace)::typeOf(wasm_extern_t const&)::Visitor::operator()|isoline::c::detail::growTable|wasm_table_set::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    // Values: a C value of another kind than its type is refused before a reference is made of it.
    { .site = "isoline::runtime::nullReference", .guard = "isoline::c::detail::toRef", .code = ISOLINE_ERROR_VALUE_MISMATCH },
    // Host functions: the caller's memory is looked up, never assumed.
    { .site = "isoline::runtime::HostContext::callerMemory", .guard = "isoline_caller_memory", .code = ISOLINE_ERROR_OUT_OF_BOUNDS },
    // Serialization and the AOT cache (cache.h): a module's size is held to the engine's limit before a byte is
    // hashed or compiled; nothing loads as compiled code before it verifies under the engine's key; the cache's
    // directory is an absolute UTF-8 path, below which its own names are fixed ("key", "entries"); a seal is of
    // the C layer's own hash and identity, its size checked first (fitsWithin(), canSeal()).
    { .site = "isoline::api::Engine::precompileWithProof", .guard = "isoline::c::detail::loadCached|isoline::c::detail::serializeModule", .code = ISOLINE_ERROR_MODULE_TOO_LARGE },
    { .site = "isoline::cache::hashModule", .guard = "isoline::c::detail::loadCached|isoline::c::detail::serializeModule|isoline::c::detail::deserializeModule", .code = ISOLINE_ERROR_MODULE_TOO_LARGE },
    { .site = "isoline::api::Engine::loadPrecompiled", .guard = "isoline::c::detail::loadCached|isoline::c::detail::deserializeModule", .code = ISOLINE_ERROR_OBJECT_REFUSED },
    { .site = "isoline::cache::verifyObject", .guard = "isoline::c::detail::deserializeModule", .code = ISOLINE_ERROR_OBJECT_REFUSED },
    { .site = "core::fs::makeNativeDescriptorFileSystem", .guard = "isoline_cache_open::$_0::operator()|isoline::c::detail::WasiHostState::create", .code = 0 },
    { .site = "isoline::cache::openUserDirectory", .guard = "isoline::c::detail::(anonymous namespace)::openIn", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::cache::loadOrCreateKey", .guard = "isoline::c::detail::(anonymous namespace)::openIn", .code = 0 },
    { .site = "isoline::cache::DirectoryCacheStorage::open", .guard = "isoline::c::detail::(anonymous namespace)::openIn", .code = 0 },
    { .site = "isoline::cache::sealObject", .guard = "isoline::c::detail::loadCached|isoline::c::detail::serializeModule", .code = 0 },
    { .site = "isoline::cache::Cache::keyFor", .guard = "isoline::c::detail::loadCached", .code = 0 },
    { .site = "isoline::cache::Cache::lookup", .guard = "isoline::c::detail::loadCached", .code = 0 },
    { .site = "isoline::cache::Cache::store", .guard = "isoline::c::detail::loadCached", .code = 0 },
    { .site = "isoline::cache::MacKey::fromBytes", .guard = "isoline::c::detail::makeEngineState", .code = 0 },
    { .site = "isoline::cache::MacKey::generate", .guard = "isoline::c::detail::makeEngineState", .code = 0 },
    // Scopes and teardowns the C layer orders: a root scope inside each entry, the store's end deferred past the
    // outermost call, a root released before its store, finalizers run once.
    // Reached through std::call_once, whose callable libstdc++ runs from inside its shared library.
    { .site = "core::async::detail::sharedStateOf(std::coroutine_handle)::'lambda'()::operator()", .guard = "isoline::c::detail::Finalizer::run|isoline::c::detail::CallbackStoreWaker::wake|isoline_component_store_new_wasi::$_0::operator()|(anonymous namespace)::enterHost|isoline::c::detail::WasiHostState::create", .code = 0, .reach = RowReach::SomeLibraries },
    { .site = "isoline::api::Engine::~Engine", .guard = "isoline::c::detail::EngineState::~EngineState|isoline::c::detail::makeEngineState", .code = 0 },
    { .site = "isoline::api::OwnedRoot::~OwnedRoot", .guard = "isoline::c::detail::HeldReference::make|isoline::c::detail::HeldReferenceState::~HeldReferenceState|isoline::c::detail::(anonymous namespace)::rootPayload|isoline::c::detail::TrapState::~TrapState", .code = 0 },
    { .site = "isoline::api::RootScope::~RootScope", .guard = "isoline::c::detail::callFunction|isoline::c::detail::getGlobal|wasm_table_get::$_0::operator()", .code = 0 },
    { .site = "isoline::api::Store::~Store", .guard = "isoline::c::detail::StoreContext::create|isoline::c::detail::StoreContext::~StoreContext", .code = 0 },
    { .site = "isoline::api::ThreadPreparation::~ThreadPreparation", .guard = "isoline_engine_prepare_thread::$_0::operator()|isoline_thread_preparation_t::~isoline_thread_preparation_t|isoline_component_func_call::$_0::operator()|isoline_component_instantiate::$_0::operator()|isoline_component_func_call_async::$_0::operator()|isoline_call_cancel::$_0::operator()|(anonymous namespace)::enterLoop|(anonymous namespace)::enterHost", .code = 0 },
    { .site = "core::fs::detail::DirectoryReader::~DirectoryReader", .guard = "*", .code = 0 },
    { .site = "core::fs::detail::NativeContext::~NativeContext", .guard = "*", .code = 0 },
    { .site = "core::fs::detail::OwnedHandle::~OwnedHandle", .guard = "*", .code = 0 },
    { .site = "core::platform::detail::PowerHandlerRegistryState::~PowerHandlerRegistryState", .guard = "*", .code = 0 },
    { .site = "isoline::api::(anonymous namespace)::ReservedMemories::~ReservedMemories", .guard = "isoline::c::detail::StoreContext::create|isoline::c::detail::StoreContext::~StoreContext|isoline::c::detail::ComponentStoreContext::create|isoline::c::detail::ComponentStoreContext::~ComponentStoreContext", .code = 0 },
    { .site = "isoline::api::Module::Contents::~Contents", .guard = "*", .code = 0 },
    { .site = "isoline::api::Module::~Module", .guard = "*", .code = 0 },
    { .site = "isoline::execution::(anonymous namespace)::SystemCodeMemory::~SystemCodeMemory", .guard = "*", .code = 0 },
    { .site = "isoline::execution::AlternateSignalStack::~AlternateSignalStack", .guard = "*", .code = 0 },
    { .site = "isoline::execution::CompiledModuleCode::~CompiledModuleCode", .guard = "*", .code = 0 },
    { .site = "isoline::interpreter::LoweredModule::~LoweredModule", .guard = "*", .code = 0 },
    { .site = "isoline::runtime::CountingArena::~CountingArena", .guard = "*", .code = 0 },
    { .site = "isoline::runtime::DispatchRowPool::~DispatchRowPool", .guard = "*", .code = 0 },
    { .site = "isoline::runtime::Interrupter::~Interrupter", .guard = "*", .code = 0 },
    { .site = "isoline::runtime::ReservedSharedMemoryAllocator::~ReservedSharedMemoryAllocator", .guard = "*", .code = 0 },
    { .site = "isoline::runtime::SharedLinearMemory::~SharedLinearMemory", .guard = "*", .code = 0 },
    // Components (P17b): loaded only through loadComponent(), which gives Component::load() the engine's own
    // validator and the caller's size, refused against the component byte cap before a byte is decoded; a
    // validation error is described from its row. A fiber is entered by its switch alone: the scan reaches
    // Fiber::run(void*) through the C callbacks' void(void*) pointers, which are the embedder's.
    { .site = "isoline::component::api::Component::load", .guard = "isoline::c::detail::loadComponent", .code = ISOLINE_ERROR_COMPONENT_DECODE },
    { .site = "isoline::component::validate::specMessage", .guard = "isoline::c::detail::ErrorRow::report", .code = ISOLINE_ERROR_COMPONENT_VALIDATION },
    { .site = "isoline::fiber::Fiber::run", .guard = "isoline::c::detail::Finalizer::run|isoline::c::detail::CallbackStoreWaker::wake|isoline_component_store_new_wasi::$_0::operator()|(anonymous namespace)::enterHost|isoline::c::detail::WasiHostState::create", .code = 0 },
    { .site = "isoline::component::api::PendingRecord::~PendingRecord", .guard = "*", .code = 0 },
    { .site = "isoline::component::runtime::CompletionQueue::~CompletionQueue", .guard = "*", .code = 0 },
    { .site = "isoline::component::runtime::(anonymous namespace)::ThreadRegistration::~ThreadRegistration", .guard = "*", .code = 0 },
    { .site = "isoline::component::runtime::(anonymous namespace)::ImplicitThreadScope::~ImplicitThreadScope", .guard = "*", .code = 0 },
    // Component values (P17b): a builder's steps pass through the C step, which refuses a spent builder; a reader's
    // position is checked against its values (Values::at()) and its kind against the read before a view is read.
    { .site = "isoline::component::canonical::ValueBuilder::scalar", .guard = "(anonymous namespace)::step", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueBuilder::endValue", .guard = "(anonymous namespace)::step", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueBuilder::string", .guard = "(anonymous namespace)::step", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueBuilder::begin", .guard = "(anonymous namespace)::step", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueBuilder::end", .guard = "(anonymous namespace)::step", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueBuilder::resource", .guard = "(anonymous namespace)::step", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueBuilder::finish", .guard = "isoline_component_value_builder_finish::$_0::operator()|isoline_wasi_run_command::$_0::operator()", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueBuilder::nextHandleOwnership", .guard = "isoline_component_value_builder_resource::$_0::operator()", .code = 0 },
    { .site = "isoline::component::canonical::Values::root", .guard = "isoline_component_values_root|isoline_wasi_run_command::$_0::operator()", .code = ISOLINE_ERROR_OUT_OF_BOUNDS },
    { .site = "isoline::component::canonical::Values::at", .guard = "isoline::c::detail::viewOf", .code = 0 },
    { .site = "isoline::component::canonical::Values::nextChild", .guard = "isoline_component_value_next_sibling", .code = 0 },
    { .site = "isoline::component::canonical::ValueView::scalarBits", .guard = "isoline_component_value_scalar_bits", .code = 0 },
    { .site = "isoline::component::canonical::ValueView::caseIndex", .guard = "isoline_component_value_case_index|isoline_wasi_run_command::$_0::operator()", .code = 0 },
    { .site = "isoline::component::canonical::ValueView::flagBits", .guard = "isoline_component_value_flag_bits", .code = 0 },
    { .site = "isoline::component::canonical::ValueView::string", .guard = "isoline_component_value_string_utf8::$_0::operator()", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueView::resource", .guard = "isoline_component_value_resource", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::canonical::ValueView::childCount", .guard = "isoline_component_value_child_count|isoline_component_value_first_child", .code = 0 },
    { .site = "isoline::component::canonical::ValueView::children", .guard = "isoline_component_value_first_child", .code = 0 },
    { .site = "isoline::component::canonical::ValueView::kind", .guard = "isoline_component_value_kind|(anonymous namespace)::shapeOf|(anonymous namespace)::consumeHostEnd|isoline_component_value_stream_consume::$_0::operator()|isoline_component_value_future_consume::$_0::operator()", .code = 0 },
    // Component stores (P17b): made through ComponentStoreContext::create(), which refuses limits that would refuse
    // every thread; ended by the context, which every entry holds, so never while busy; entered with the thread
    // prepared and the context held; their handles refused once the store is deleted.
    { .site = "isoline::component::api::ComponentStore::ComponentStore", .guard = "isoline::c::detail::ComponentStoreContext::create", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::api::ComponentStore::~ComponentStore", .guard = "isoline::c::detail::ComponentStoreContext::create|isoline::c::detail::ComponentStoreContext::~ComponentStoreContext", .code = 0 },
    { .site = "isoline::component::api::ComponentStore::instantiate", .guard = "isoline_component_instantiate::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::ComponentStore::runtime", .guard = "isoline_component_func_arguments::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::component::api::ComponentInstance::call", .guard = "isoline_component_func_call::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::ComponentInstance::function", .guard = "isoline_component_instance_func::$_0::operator()|isoline_wasi_run_command::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::component::api::ComponentFunction::type", .guard = "isoline_component_func_arguments::$_0::operator()", .code = ISOLINE_ERROR_STORE_DELETED },
    { .site = "isoline::component::api::Linker::defineModule", .guard = "isoline_component_linker_define_module::$_0::operator()", .code = 0 },
    { .site = "isoline::component::canonical::ValueBuilder::ValueBuilder", .guard = "isoline::c::detail::newValueBuilder|isoline_wasi_run_command::$_0::operator()", .code = 0 },
    { .site = "isoline::component::canonical::Trap::message", .guard = "isoline::c::detail::endOfCall|(anonymous namespace)::messageOf|isoline::c::detail::ErrorRow::report|isoline_component_new_own::$_0::operator()|(anonymous namespace)::streamError|(anonymous namespace)::consumeHostEnd|isoline_component_value_stream_consume::$_0::operator()|isoline_component_value_future_consume::$_0::operator()", .code = 0 },
    // The store's loop and async calls (P17b): each entry locks its store first and enters it, the thread prepared;
    // the loop is refused from inside the store (REENTRANT_CALL) before the C++ loop is asked, and a call's handle
    // reaches its store's state only through the PendingCall's own alive token.
    { .site = "isoline::component::api::ComponentStore::callAsync", .guard = "isoline_component_func_call_async::$_0::operator()|isoline_wasi_run_command::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::ComponentStore::tick", .guard = "(anonymous namespace)::enterLoop|(anonymous namespace)::enterHost", .code = 0 },
    { .site = "isoline::component::api::ComponentStore::runUntil", .guard = "(anonymous namespace)::enterLoop", .code = 0 },
    { .site = "isoline::component::api::PendingCall::cancel", .guard = "isoline_call_cancel::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::PendingCall::takeResults", .guard = "isoline_call_take_results::$_0::operator()|isoline_wasi_run_command::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::PendingCall::~PendingCall", .guard = "isoline_call_delete|isoline_component_func_call_async::$_0::operator()|isoline_wasi_run_command::$_0::operator()", .code = 0 },
    // Host interfaces (P17b): defined whole by define_interface(), which checks every item is bound before a type is
    // built, builds them over a binding of the linker's own arena, and defines them under the interface's resolved
    // name and its items' WIT names, each a valid extern name; an own is made only through a caller, which exists
    // for one host callback, outside any caller code.
    { .site = "isoline::wit::component::ComponentTypeBuilder::ComponentTypeBuilder", .guard = "isoline_component_linker_define_interface::$_0::operator()", .code = 0 },
    { .site = "isoline::wit::component::ComponentTypeBuilder::function", .guard = "isoline_component_linker_define_interface::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::Linker::defineResource", .guard = "isoline_component_linker_define_interface::$_0::operator()|isoline_wasi_host_define::$_0::operator()|isoline_wasi_host_define_http::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::Linker::defineFunction", .guard = "isoline_component_linker_define_interface::$_0::operator()|isoline_wasi_host_define::$_0::operator()|isoline_wasi_host_define_http::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::Linker::defineAsyncFunction", .guard = "isoline_component_linker_define_interface::$_0::operator()|isoline_wasi_host_define::$_0::operator()|isoline_wasi_host_define_http::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::HostComponentContext::newOwn", .guard = "isoline_component_new_own::$_0::operator()", .code = 0 },
    // Asynchronous host functions (P17b): the C completion's flags refuse a second settlement before any cancel
    // request, a cancelled() before its cancel callback ran, and a second cancel callback, which the C++ completion
    // checks as its preconditions.
    { .site = "isoline::component::runtime::HostSettlement::settle", .guard = "isoline_host_completion_resolve::$_0::operator()|isoline_host_completion_fail", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::runtime::HostSettlement::settleCancelled", .guard = "isoline_host_completion_cancelled", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::runtime::HostSettlement::onCancel", .guard = "isoline_host_completion_on_cancel::$_0::operator()", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    // Byte streams and futures (P17b): a host end is made, built into a value and handed over by buildHostEnd(),
    // which holds the live store on its thread, so the handle it made names an end; a guest's end is read only once
    // its value's kind is checked, adopted, and piped through a handle that names it; a guest's buffer is reached
    // only through the destination or source lent to the callback that serves it.
    { .site = "isoline::component::api::detail::HostEnd::make", .guard = "(anonymous namespace)::buildHostEnd|isoline_component_value_builder_stream::$_0::operator()|isoline_component_value_builder_future::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::detail::HostEnd::end", .guard = "(anonymous namespace)::buildHostEnd|isoline_component_value_builder_stream::$_0::operator()|isoline_component_value_builder_future::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::HostEndAccess::handOverOf", .guard = "(anonymous namespace)::buildHostEnd|isoline_component_value_builder_stream::$_0::operator()|isoline_component_value_builder_future::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::detail::HostEnd::claim", .guard = "(anonymous namespace)::consumeHostEnd|isoline_component_value_stream_consume::$_0::operator()|isoline_component_value_future_consume::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::detail::HostEnd::attach", .guard = "(anonymous namespace)::consumeHostEnd|isoline_component_value_stream_consume::$_0::operator()|isoline_component_value_future_consume::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::detail::HostEnd::~HostEnd", .guard = "(anonymous namespace)::buildHostEnd|isoline_component_value_builder_stream::$_0::operator()|isoline_component_value_builder_future::$_0::operator()|(anonymous namespace)::consumeHostEnd|isoline_component_value_stream_consume::$_0::operator()|isoline_component_value_future_consume::$_0::operator()", .code = 0 },
    { .site = "isoline::component::canonical::ValueView::endValue", .guard = "(anonymous namespace)::consumeHostEnd|isoline_component_value_stream_consume::$_0::operator()|isoline_component_value_future_consume::$_0::operator()", .code = ISOLINE_ERROR_INVALID_ARGUMENT },
    { .site = "isoline::component::api::Destination::writeDirect", .guard = "isoline_stream_destination_write", .code = 0 },
    { .site = "isoline::component::api::Source::readDirect", .guard = "isoline_stream_source_read", .code = 0 },
    { .site = "isoline::component::canonical::Values::~Values", .guard = "*", .code = 0 },
    // What an asynchronous host function's arguments are charged, given back as the call settles or its host's end
    // goes, on any path: exactly what was charged, which is nothing for a C host function and something for WASI's.
    { .site = "isoline::component::canonical::LiveCharge::~LiveCharge", .guard = "*", .code = 0 },
    { .site = "isoline::component::canonical::ValueBuilder::~ValueBuilder", .guard = "*", .code = 0 },
    // WASI (P17b Task 10): the host defines its interfaces in the linker's own arena, from types its bindings
    // generated; a store's WASI context draws its seed from the system's random source, which does not fail on a
    // supported platform; the loop's second-operation contract is reached only through the void(void*) callbacks.
    // A WASI store's host calls, requireStoreOnLoopThread() among them, lie beneath ComponentStore::tick and the
    // call rows: every entry into a WASI store refuses a thread other than the one driving its host first
    // (ComponentStoreContext::isDrivenElsewhere(), REENTRANT_CALL). A host's end turns its loop until its stores'
    // tasks ended; core-cpp's in-memory socket, which core::net compiles in, is a type shared_ptr may manage.
    // The network rules' parsers refuse what does not parse as values; wasi:http's request runs and a store's
    // host objects end with their owners.
    { .site = "isoline::c::detail::WasiHostState::~WasiHostState", .guard = "*", .code = 0 },
    { .site = "core::net::testing::InMemorySocket::~InMemorySocket", .guard = "*", .code = 0 },
    { .site = "core::net::EventLoop::~EventLoop", .guard = "*", .code = 0 },
    { .site = "isoline::component::api::ComponentInstance::argumentsFor", .guard = "isoline_wasi_run_command::$_0::operator()", .code = 0 },
    { .site = "isoline::component::api::typed::detail::SignatureTraits::spec", .guard = "isoline_wasi_host_define::$_0::operator()|isoline_wasi_host_define_http::$_0::operator()", .code = 0 },
    { .site = "isoline::wasi::policy::parseNetworkRule", .guard = "isoline_wasi_options_add_network_rule::$_0::operator()", .code = 0 },
    { .site = "isoline::wasi::policy::parseLookupRule", .guard = "isoline_wasi_options_add_lookup::$_0::operator()", .code = 0 },
    { .site = "isoline::wasi::http::(anonymous namespace)::RequestRun::~RequestRun", .guard = "*", .code = 0 },
    { .site = "isoline::component::api::HostObjectTable::~HostObjectTable", .guard = "*", .code = 0 },
    { .site = "core::http::(anonymous namespace)::PooledBodyReader::~PooledBodyReader", .guard = "*", .code = 0 },
    { .site = "core::detail::fillFromSystemRandom", .guard = "isoline_component_store_new_wasi::$_0::operator()", .code = 0 },
    { .site = "core::net::contract::secondOperationArmed", .guard = "isoline::c::detail::Finalizer::run|isoline::c::detail::CallbackStoreWaker::wake|isoline_component_store_new_wasi::$_0::operator()|(anonymous namespace)::enterHost|isoline::c::detail::WasiHostState::create", .code = 0 },
});
// clang-format on

} // namespace isoline::c::detail
