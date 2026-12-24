# SPDX-License-Identifier: Apache-2.0

# The component model (P11): isoline_component, on isoline_core's public layers and nothing else.
# isoline_core links no component code.
add_library(isoline_component STATIC)
add_library(isoline::component ALIAS isoline_component)
target_sources(isoline_component
    PRIVATE
        binary/Decoder.cpp
        binary/Encoder.cpp
        binary/Grammar.hpp
        types/TypeArena.cpp
        canonical/GuestMemory.cpp
        canonical/Layout.cpp
        canonical/LiftLower.cpp
        canonical/LiftSteps.hpp
        canonical/Strings.cpp
        canonical/Trap.cpp
        canonical/Unicode.hpp
        canonical/Values.cpp
        validate/CoreTypes.cpp
        validate/Names.cpp
        validate/Subtyping.cpp
        runtime/AsyncBuiltins.cpp
        runtime/BuiltinCalls.cpp
        runtime/Builtins.cpp
        runtime/ElementTypes.cpp
        runtime/HandleTable.cpp
        runtime/ComponentPlan.cpp
        runtime/Forwarding.cpp
        runtime/Resources.cpp
        runtime/Completions.cpp
        runtime/HostEnds.cpp
        runtime/ComponentStore.cpp
        runtime/HostCalls.cpp
        runtime/PassedValues.cpp
        runtime/Calls.cpp
        runtime/Waitables.cpp
        runtime/Streams.cpp
        runtime/StreamBuiltins.cpp
        runtime/Threads.cpp
        runtime/Scheduler.cpp
        runtime/FiberWaiting.cpp
        validate/Validator.cpp
        api/AsyncHost.cpp
        api/HostObjects.cpp
        api/HostStreams.cpp
        api/Component.cpp
        api/ComponentStore.cpp
        api/Linker.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Features.hpp
            Limits.hpp
            binary/Component.hpp
            binary/Decoder.hpp
            binary/Encoder.hpp
            types/TypeArena.hpp
            canonical/GuestMemory.hpp
            canonical/Layout.hpp
            canonical/LiftLower.hpp
            canonical/Strings.hpp
            canonical/Trap.hpp
            canonical/Values.hpp
            validate/CoreTypes.hpp
            validate/Names.hpp
            validate/Subtyping.hpp
            validate/ValidatedComponent.hpp
            runtime/AsyncBuiltins.hpp
            runtime/BuiltinCalls.hpp
            runtime/Builtins.hpp
            runtime/ElementTypes.hpp
            runtime/HandleTable.hpp
            runtime/ComponentPlan.hpp
            runtime/Forwarding.hpp
            runtime/Resources.hpp
            runtime/Completions.hpp
            runtime/HostCalls.hpp
            runtime/ComponentStore.hpp
            runtime/Calls.hpp
            runtime/Waitables.hpp
            runtime/Streams.hpp
            runtime/StreamBuiltins.hpp
            runtime/Growth.hpp
            runtime/CallSides.hpp
            runtime/PassedValues.hpp
            runtime/GuestThreads.hpp
            runtime/Threads.hpp
            runtime/Scheduler.hpp
            runtime/FiberWaiting.hpp
            validate/Validator.hpp
            api/AsyncHost.hpp
            api/Bindings.hpp
            api/HostObjects.hpp
            api/HostStreams.hpp
            api/Component.hpp
            api/CallError.hpp
            api/ComponentStore.hpp
            api/Linker.hpp
            api/Typed.hpp)
target_compile_features(isoline_component PUBLIC cxx_std_23)
target_link_libraries(isoline_component PUBLIC isoline::core)
# The scheduler's switch sites (scripts/check-thread-local.py's SWITCH_SITES): never inlined (D7).
set_property(SOURCE runtime/AsyncBuiltins.cpp runtime/Calls.cpp runtime/Scheduler.cpp runtime/Threads.cpp
             APPEND PROPERTY COMPILE_DEFINITIONS
             "${ISOLINE_FIBER_SWITCH_SITE_DEFINITION}")
isoline_apply_target_policy(isoline_component)
# After the policy, as isoline_core: its checks are spelled through the contracts seam too.
isoline_apply_language_features(isoline_component)

# Component text (Task 18): isoline_component_text reads and writes the component text format, on
# isoline_text and isoline_component; isoline_text never links it back (D13).
add_library(isoline_component_text STATIC)
add_library(isoline::component_text ALIAS isoline_component_text)
target_sources(isoline_component_text
    PRIVATE
        text/ComponentReader.cpp
        text/ComponentWriter.cpp
        text/Forms.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            text/ComponentReader.hpp
            text/ComponentWriter.hpp
            text/Forms.hpp)
target_link_libraries(isoline_component_text PUBLIC isoline::component isoline::text)
isoline_apply_target_policy(isoline_component_text)
isoline_apply_language_features(isoline_component_text)

# core::async coroutines as asynchronous host functions (P12 D11, api/typed/AsyncTask.hpp): header-only, on
# isoline_component and core::async, so that the component library itself never links core::async.
add_library(isoline_component_async_task INTERFACE)
add_library(isoline::component_async_task ALIAS isoline_component_async_task)
target_sources(isoline_component_async_task
    INTERFACE FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            api/typed/AsyncTask.hpp)
target_link_libraries(isoline_component_async_task INTERFACE isoline::component core::async)

if(ISOLINE_TESTING)
    # Every *_test.cpp under src/isoline/component/ is one translation unit of the component unit-test
    # binary; isoline_test leaves them out.
    file(GLOB_RECURSE isolineComponentTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_component_test ${isolineComponentTestSources})
    # The stress collector (garbagecollection/testing/StressCollector.hpp), which the fiber-root tests put a
    # store's core store under (FiberRoots_test.cpp).
    target_sources(isoline_component_test PRIVATE
                   "${PROJECT_SOURCE_DIR}/src/isoline/garbagecollection/testing/StressCollector.cpp")
    # The store and call tests write their core modules in the text format; isoline::symbols shows a stopped
    # component's (api/ComponentSymbols_test.cpp).
    target_link_libraries(isoline_component_test PRIVATE isoline::component isoline::component_text
                          isoline::component_async_task isoline::symbols isoline::text core::platform
                          Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_component_test TEST)
    # Typed_test.cpp instantiates every TypeOf row's direct route for many types: more sections than an MSVC
    # object file holds by default.
    if(MSVC)
        set_source_files_properties(api/Typed_test.cpp PROPERTIES COMPILE_OPTIONS /bigobj)
    endif()
    # The deep-nesting call tests run on threads of a measured stack size (runtime/testing/StackThread.hpp).
    if(WIN32)
        target_sources(isoline_component_test PRIVATE runtime/testing/StackThreadWindows.cpp)
    else()
        target_sources(isoline_component_test PRIVATE runtime/testing/StackThreadPosix.cpp)
    endif()
    # The [memory] cases (a hostile guest's lying lengths) run apart, under a hard memory cap, so that a
    # broken bound fails small instead of starving a shared machine.
    # The cases in shards, each its own CTest entry, so that a slow host (s390x under qemu-user takes some
    # 600 s for the whole) runs them in parallel and no one entry nears its timeout (cmake/IsolineShardedTest.cmake).
    isoline_add_sharded_test(NAME isoline_component_test TARGET isoline_component_test SHARDS 4 ARGS "~[memory]"
                             LABELS unit)
    isoline_add_capped_test(NAME isoline_component_test_memory TARGET isoline_component_test LABELS unit
                            ARGS "[memory]")
    # The guide's generated blocks are checked against their tables (CallError.docsMatchTable), and
    # api/testing/EngineRows.hpp's guard-page row follows the build's rule (cmake/IsolineOptions.cmake).
    target_compile_definitions(isoline_component_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                              ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
    # Moving a store while its call runs is a contract violation: the hidden case reports it and exits.
    isoline_add_contract_test(NAME isoline_component_contract_store_moved_while_busy SPELLING contract
                              CHECK "[^\n]*isBusyState[^\n]*"
                              COMMAND isoline_component_test "ComponentStore.movedWhileBusyIsAContractViolation")
    # A direct call given another function's plan is a contract violation (ComponentInstance::callDirect()).
    isoline_add_contract_test(NAME isoline_component_contract_direct_plan_of_another_function SPELLING contract
                              CHECK "[^\n]*plan[.]lifted[^\n]*"
                              COMMAND isoline_component_test
                                      "Typed.directCallWithAnotherFunctionsPlanIsAContractViolation")
    # A direct call that observes the task it may not have is a contract violation (runtime::NoHandleOps).
    isoline_add_contract_test(NAME isoline_component_contract_direct_call_observes_no_task SPELLING contract
                              CHECK "false"
                              COMMAND isoline_component_test
                                      "Typed.directCallObservingATaskIsAContractViolation")
    # A direct call's lowering or lifting that calls into the store is a contract violation
    # (runtime::ComponentStore::enterCall(), runtime::CallerCode).
    isoline_add_contract_test(NAME isoline_component_contract_direct_caller_code_reenters SPELLING require
                              CHECK "[^\n]*_callerCode == CallerCode::Outside[^\n]*"
                              COMMAND isoline_component_test
                                      "Typed.directCallerCodeReenteringIsAContractViolation")
    # A drop or a host resource made from a direct call's lowering or lifting: the same contract.
    isoline_add_contract_test(NAME isoline_component_contract_direct_caller_code_drops SPELLING require
                              CHECK "[^\n]*_callerCode == CallerCode::Outside[^\n]*"
                              COMMAND isoline_component_test "Typed.directCallerCodeDroppingIsAContractViolation")
    isoline_add_contract_test(NAME isoline_component_contract_direct_caller_code_makes_host_resource
                              SPELLING require CHECK "[^\n]*_callerCode == CallerCode::Outside[^\n]*"
                              COMMAND isoline_component_test
                                      "Typed.directCallerCodeMakingAHostResourceIsAContractViolation")
    # A host's in-place access to a copy's bytes that calls into the store: the same contract
    # (runtime::NoStoreEntry).
    isoline_add_contract_test(NAME isoline_component_contract_host_stream_direct_reenters SPELLING require
                              CHECK "[^\n]*_callerCode == CallerCode::Outside[^\n]*"
                              COMMAND isoline_component_test
                                      "HostStreams.directBytesWithStoreEntryIsAContractViolation")
    # A big-endian host offers no direct buffers (HostStreams.hpp's IsDirectRow): the case skips there, with
    # this reason.
    set_tests_properties(isoline_component_contract_host_stream_direct_reenters PROPERTIES
                         SKIP_REGULAR_EXPRESSION "no direct buffers on a big-endian host")
    # An own among values passed as holding none (PassedValues::withoutOwns()): a contract violation.
    isoline_add_contract_test(NAME isoline_component_contract_passed_without_owns SPELLING contract
                              CHECK "ownsOf[(]values[)][.]empty[(][)]"
                              COMMAND isoline_component_test "Calls.ownsPassedAsWithoutAreAContractViolation")
    # A host completion settled twice, or cancelled though nobody asked (HostCompletion): contract violations.
    isoline_add_contract_test(NAME isoline_component_contract_completion_settled_twice SPELLING contract
                              CHECK "!hasAll[(]before, Claimed[)]"
                              COMMAND isoline_component_test "HostCalls.settledTwiceIsAContractViolation")
    isoline_add_contract_test(NAME isoline_component_contract_completion_cancelled_unasked SPELLING contract
                              CHECK "[^\n]*CancelRequested[^\n]*"
                              COMMAND isoline_component_test "HostCalls.cancelledUnaskedIsAContractViolation")
    # The same two through the API's asynchronous host functions (api/AsyncHost.hpp).
    isoline_add_contract_test(NAME isoline_component_contract_async_host_settled_twice SPELLING contract
                              CHECK "!hasAll[(]before, Claimed[)]"
                              COMMAND isoline_component_test "AsyncHost.secondSettleIsAContractViolation")
    isoline_add_contract_test(NAME isoline_component_contract_async_host_cancelled_unasked SPELLING contract
                              CHECK "[^\n]*CancelRequested[^\n]*"
                              COMMAND isoline_component_test "AsyncHost.cancelledWithoutRequestIsAContractViolation")
    # A wait attached while not Queued (CompletionQueue::attach()): a contract violation.
    isoline_add_contract_test(NAME isoline_component_contract_completions_attach_not_queued SPELLING contract
                              CHECK "[^\n]*== WaitState::Queued"
                              COMMAND isoline_component_test
                                      "Completions.attachingAWaitNotQueuedIsAContractViolation")
    # A loop's drain with no step budget running (api::Store::enterHostWork()): a contract violation.
    isoline_add_contract_test(NAME isoline_component_contract_drain_without_step_budget SPELLING contract
                              CHECK "_runtime[.]isStepBudgetRunning[(][)]"
                              COMMAND isoline_component_test
                                      "Completions.drainWithNoStepBudgetIsAContractViolation")
    # A wait attached to a closed queue (CompletionQueue::attach()): a contract violation.
    isoline_add_contract_test(NAME isoline_component_contract_completions_attach_closed SPELLING contract
                              CHECK "_state == QueueState::Open && _attached == nullptr[^\n]*"
                              COMMAND isoline_component_test
                                      "Completions.attachingToAClosedQueueIsAContractViolation")
    # A queue closed with a wait attached (CompletionQueue::close()): a contract violation.
    isoline_add_contract_test(NAME isoline_component_contract_completions_close_attached SPELLING contract
                              CHECK "_attached == nullptr"
                              COMMAND isoline_component_test "Completions.closingWhileAttachedIsAContractViolation")
    # A second wait attached while one is (CompletionQueue::attach()): a contract violation.
    isoline_add_contract_test(NAME isoline_component_contract_completions_attach_twice SPELLING contract
                              CHECK "[^\n]*_attached == nullptr[^\n]*"
                              COMMAND isoline_component_test "Completions.attachingTwiceIsAContractViolation")
    # Destroying a store inside one of its own calls is a contract violation (~ComponentStore).
    isoline_add_contract_test(NAME isoline_component_contract_store_destroyed_while_busy SPELLING contract
                              CHECK "[^\n]*isBusy[(][)][^\n]*"
                              COMMAND isoline_component_test "ComponentStore.destroyedWhileBusyIsAContractViolation")
    # So is destroying it from a host destructor its lockdown's release runs (ComponentStore::unwindIfLockedDown()).
    isoline_add_contract_test(NAME isoline_component_contract_store_destroyed_while_releasing SPELLING contract
                              CHECK "[^\n]*isBusy[(][)][^\n]*"
                              COMMAND isoline_component_test
                                      "ComponentStore.destroyedWhileReleasingIsAContractViolation")
    # Limits that refuse every thread the store would make refuse the store (checkStoreLimits(), Limits.hpp).
    isoline_add_contract_test(NAME isoline_component_contract_store_limits_unsatisfiable SPELLING require
                              CHECK "[^\n]*checkStoreLimits[(]limits[)][^\n]*"
                              COMMAND isoline_component_test "Contract.ComponentStore.unsatisfiableLimits")
    # A task outlives its threads: ending it under a live one is a contract violation (TaskTable::end()).
    isoline_add_contract_test(NAME isoline_component_contract_task_ended_under_its_thread SPELLING contract
                              CHECK "[^\n]*_threadCount == 0[^\n]*"
                              COMMAND isoline_component_test "Contract.Threads.endingATaskWithALiveThread")
    # A thread blocks only on its own fiber, checked before the block changes anything (Thread::block()).
    isoline_add_contract_test(NAME isoline_component_contract_thread_blocks_off_its_fiber SPELLING require
                              CHECK "[^\n]*_current == this[^\n]*[(]thread untouched[)]"
                              COMMAND isoline_component_test "Contract.Threads.blockingOffItsFiber")
endif()
