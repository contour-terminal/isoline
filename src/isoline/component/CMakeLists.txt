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
        concurrency/Events.cpp
        concurrency/Profile.cpp
        runtime/Builtins.cpp
        runtime/HandleTable.cpp
        runtime/ComponentPlan.cpp
        runtime/Resources.cpp
        runtime/ComponentStore.cpp
        runtime/Calls.cpp
        validate/Validator.cpp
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
            concurrency/Events.hpp
            concurrency/Profile.hpp
            runtime/Builtins.hpp
            runtime/HandleTable.hpp
            runtime/ComponentPlan.hpp
            runtime/Resources.hpp
            runtime/ComponentStore.hpp
            runtime/Calls.hpp
            validate/Validator.hpp
            api/Component.hpp
            api/CallError.hpp
            api/ComponentStore.hpp
            api/Linker.hpp
            api/Typed.hpp)
target_compile_features(isoline_component PUBLIC cxx_std_23)
target_link_libraries(isoline_component PUBLIC isoline::core)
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

if(ISOLINE_TESTING)
    # Every *_test.cpp under src/isoline/component/ is one translation unit of the component unit-test
    # binary; isoline_test leaves them out.
    file(GLOB_RECURSE isolineComponentTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_component_test ${isolineComponentTestSources})
    # The store and call tests write their core modules in the text format.
    target_link_libraries(isoline_component_test PRIVATE isoline::component isoline::component_text isoline::text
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
    # The suite runs as one ctest entry per group of test-name prefixes, a module's directory each, so that
    # ctest runs them in parallel and each has a timeout of its own: whole, it takes about seven minutes under
    # ASan on a loaded machine. Each row is `name|prefixes`; "rest" runs every case no row names. The
    # [memory] cases run apart (below), and hidden cases only by name.
    set(isolineComponentTestGroups
        "validate|Validator,Subtyping,Names,CoreTypes"
        "binary|Decoder,Encoder,Component,Builder,TypeArena"
        "typed|Typed"
        "calls|Calls,Linker,Extension,HostFunctions,HostResources"
        "runtime|ComponentStore,ComponentPlan,Handles,HandleTable,Resources,ResourceTypeTable,Builtins"
        "canonical|Values,LiftLower,Strings,Lists,Layout,Flatten,Trap,ChargedVector,LiveBytesBudget,ScratchPool"
        "text|ComponentReader,ComponentWriter,Forms,TopLevel")
    # Measured under ASan with `ctest -j6` on a loaded, niced machine: text 208 s (its mutation sweep 95 s
    # alone), canonical 151 s, binary 69 s, the others under 45 s; wine runs the whole binary in 140 s. Ten
    # minutes leave room for a slower runner, fifteen for an emulator.
    set(isolineComponentTestTimeout 600)
    if(CMAKE_CROSSCOMPILING_EMULATOR)
        set(isolineComponentTestTimeout 900)
    endif()
    # Catch2 joins its arguments with spaces into one filter, where a space ANDs and a comma ORs, binding
    # looser: so each prefix carries its own exclusions, `P.* ~[memory] ~[.],Q.* ~[memory] ~[.]`. The escaped
    # `\;` keeps a prefix's three arguments one entry of `names` until the join, which add_test splits again.
    set(isolineComponentRest "~[memory]")
    foreach(group IN LISTS isolineComponentTestGroups)
        string(REPLACE "|" ";" fields "${group}")
        list(GET fields 0 groupName)
        list(GET fields 1 prefixes)
        string(REPLACE "," ";" prefixes "${prefixes}")
        set(names "")
        foreach(prefix IN LISTS prefixes)
            list(APPEND names "${prefix}.*\;~[memory]\;~[.]")
            list(APPEND isolineComponentRest "~${prefix}.*")
        endforeach()
        list(JOIN names "," names)
        add_test(NAME isoline_component_test_${groupName} COMMAND isoline_component_test ${names})
        set_tests_properties(isoline_component_test_${groupName} PROPERTIES LABELS unit
                             TIMEOUT ${isolineComponentTestTimeout})
    endforeach()
    add_test(NAME isoline_component_test_rest COMMAND isoline_component_test ${isolineComponentRest})
    set_tests_properties(isoline_component_test_rest PROPERTIES LABELS unit TIMEOUT ${isolineComponentTestTimeout})
    # The [memory] cases (a hostile guest's lying lengths) run apart, under a hard memory cap, so that a
    # broken bound fails small instead of starving a shared machine.
    isoline_add_capped_test(NAME isoline_component_test_memory TARGET isoline_component_test LABELS unit
                            ARGS "[memory]")
    # The guide's generated blocks are checked against their tables (CallError.docsMatchTable).
    target_compile_definitions(isoline_component_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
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
    # Destroying a store inside one of its own calls is a contract violation (~ComponentStore).
    isoline_add_contract_test(NAME isoline_component_contract_store_destroyed_while_busy SPELLING contract
                              CHECK "[^\n]*isBusy[(][)][^\n]*"
                              COMMAND isoline_component_test "ComponentStore.destroyedWhileBusyIsAContractViolation")
endif()
