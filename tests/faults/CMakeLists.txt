# SPDX-License-Identifier: Apache-2.0

# The fault probe (FaultProbe.hpp): outcomes that end a process, each a ctest that runs one scenario under
# expect_fault.py and asserts how it ends. Label faults (and guardpages, which a ThreadSanitizer run leaves
# out: it installs a fault handler). The platform's scenarios are a file of their own, chosen here.
if(WIN32)
    set(faultProbeScenarios FaultProbeWindows.cpp)
else()
    set(faultProbeScenarios FaultProbePosix.cpp)
endif()
# CompileOne (the execution suites' harness) compiles and runs the guard-page scenarios' code.
add_executable(isoline_fault_probe FaultProbeMain.cpp ${faultProbeScenarios}
               "${PROJECT_SOURCE_DIR}/src/isoline/execution/testing/CompileOne.cpp")
target_link_libraries(isoline_fault_probe PRIVATE isoline::core isoline::text)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(isoline_fault_probe PRIVATE Threads::Threads)
endif()
# TEST: an unhandled exception ends it with its code rather than opening a dialog (core::testing_dialogs).
isoline_apply_target_policy(isoline_fault_probe TEST)

# The branch-target probe (src/isoline/execution/testing/BranchTargetProbe.cpp): built everywhere, run where
# PROT_BTI exists (Linux arm64, below).
add_executable(isoline_branch_target_probe
               "${PROJECT_SOURCE_DIR}/src/isoline/execution/testing/BranchTargetProbe.cpp")
target_link_libraries(isoline_branch_target_probe PRIVATE isoline::core)
isoline_apply_target_policy(isoline_branch_target_probe TEST)

find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
    return()
endif()

# The script itself, on fake probes.
add_test(NAME fault.expectFaultSelftest
         COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/expect_fault_test.py")
set_tests_properties(fault.expectFaultSelftest PROPERTIES LABELS lint TIMEOUT 120)

# One row per test: its name, the systems it runs on (POSIX, LINUX, WINDOWS; POSIX_COMPILED and
# WINDOWS_COMPILED where compiled code runs on the host; POSIX_CODE_MEMORY and WINDOWS_CODE_MEMORY where the
# platform row has code memory, its architecture not Other; ASAN in an AddressSanitizer build), the scenario, the
# expected ending, the ending macOS has instead where it differs (- for none), and text its output must hold
# (- for none; no spaces: underscores stand for them).
set(faultProbeTests
    "hostFaultDiesWithTheOriginalSignal|POSIX|host-fault|signal:SEGV|-|-"
    "hostFaultDiesWithTheOriginalSignal|WINDOWS|host-fault|windows:0xC0000005|-|-"
    "hostFaultAfterUninstallDies|POSIX|host-fault-after-uninstall|signal:SEGV|-|-"
    "hostFaultAfterUninstallDies|WINDOWS|host-fault-after-uninstall|windows:0xC0000005|-|-"
    # Where compiled code runs: a host function's fault under guard-page code on the stack chains.
    "hostFaultDuringAGuestCallStillChains|POSIX_COMPILED|host-fault-in-host-call|signal:SEGV|-|the_guest's_fault_trapped"
    "hostFaultDuringAGuestCallStillChains|WINDOWS_COMPILED|host-fault-in-host-call|windows:0xC0000005|-|the_guest's_fault_trapped"
    # Sealed code is never writable to any thread, on any platform row, neither the one that sealed it nor
    # one started after: the write faults, SIGSEGV or (macOS, behind MAP_JIT) SIGBUS, after the positive
    # control ran the code.
    "writeToSealedCodeFaults|POSIX_CODE_MEMORY|write-sealed-code|signal:SEGV,signal:BUS|-|the_sealed_code_ran"
    "writeToSealedCodeFaults|WINDOWS_CODE_MEMORY|write-sealed-code|windows:0xC0000005|-|the_sealed_code_ran"
    "writeToSealedCodeFromAFreshThreadFaults|POSIX_CODE_MEMORY|write-sealed-code-fresh-thread|signal:SEGV,signal:BUS|-|the_sealed_code_ran"
    "writeToSealedCodeFromAFreshThreadFaults|WINDOWS_CODE_MEMORY|write-sealed-code-fresh-thread|windows:0xC0000005|-|the_sealed_code_ran"
    "chainsToAPreviousSigInfoHandler|POSIX|chain-to-siginfo|exit:42|-|-"
    "chainAppliesThePreviousMask|POSIX|chain-to-siginfo-with-mask|exit:44|-|-"
    "chainsToAPlainHandler|POSIX|chain-to-plain|exit:43|-|-"
    "previousIgnoreIsTreatedAsDefault|POSIX|previous-ignore|signal:SEGV|-|-"
    "uninstallUnderAnotherHandlerPassesThrough|POSIX|uninstall-under-another|signal:SEGV|-|the_handler_over_Isoline's_ran"
    "sentSegvDies|POSIX|sent-segv|signal:SEGV|-|-"
    # macOS cannot tell a sent SIGSEGV from a fault (ChainActionTable's known limitation): fatal there.
    "sentSegvUnderIgnoreContinues|POSIX|sent-segv-previous-ignore|exit:0|signal:SEGV|-"
    "linuxBusErrorIsNeverIntercepted|LINUX|truncated-mapping-bus|signal:BUS|-|-"
    # The previous handler's own status, which only a clean chain on Isoline's alternate stack reaches;
    # whichever signal the overflow raises (macOS: SIGSEGV or SIGBUS), both go to that handler.
    "hostStackOverflowOnAPreparedThread|POSIX|host-stack-overflow-prepared|exit:47|-|-"
    # Under AddressSanitizer with its own SIGSEGV handler installed first: Isoline's goes over it, and a host
    # fault still reaches ASan's, which reports it and exits with its status.
    "hostFaultStillReachesTheSanitizer|ASAN|host-fault|exit:1|-|AddressSanitizer:_SEGV")
if(WIN32)
    set(faultProbeSystems WINDOWS)
elseif(ISOLINE_TARGET_LINUX)
    set(faultProbeSystems POSIX LINUX)
else()
    set(faultProbeSystems POSIX)
endif()
if(ISOLINE_SANITIZE STREQUAL "address")
    list(APPEND faultProbeSystems ASAN)
endif()
get_property(faultProbePlatformRow GLOBAL PROPERTY ISOLINE_PLATFORM_ROW)
# An Other architecture has no code memory (its rows are Unavailable), so nothing can be sealed to write to.
if(NOT faultProbePlatformRow MATCHES "\\|Other$")
    list(TRANSFORM faultProbeSystems APPEND _CODE_MEMORY OUTPUT_VARIABLE faultProbeCodeMemorySystems)
    list(FILTER faultProbeCodeMemorySystems INCLUDE REGEX "^(POSIX|WINDOWS)_CODE_MEMORY$")
endif()
get_property(faultProbeHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(faultProbeHostRunsCompiledCode)
    list(TRANSFORM faultProbeSystems APPEND _COMPILED OUTPUT_VARIABLE faultProbeCompiledSystems)
    list(FILTER faultProbeCompiledSystems INCLUDE REGEX "^(POSIX|WINDOWS)_COMPILED$")
    list(APPEND faultProbeSystems ${faultProbeCompiledSystems})
endif()
list(APPEND faultProbeSystems ${faultProbeCodeMemorySystems})
# AddressSanitizer keeps out of the way (no SIGSEGV or SIGBUS handler of its own), so that the previous
# disposition is the scenario's; wine starts no debugger for an unhandled exception.
set(faultProbeEnvironment
    "ASAN_OPTIONS=handle_segv=0:handle_sigbus=0:allow_user_segv_handler=1"
    "WINEDLLOVERRIDES=winedbg.exe=d")
# The ASAN rows keep AddressSanitizer's own handler, under Isoline's.
set(faultProbeEnvironment_ASAN "ASAN_OPTIONS=handle_segv=1:allow_user_segv_handler=1")
# A scenario that cannot run on this host (ProbeExit::GuardPageCodeWithheld: guard-page code its backend
# withholds) exits with this status, which the test counts as skipped.
set(faultProbeSkipStatus 10)
foreach(row IN LISTS faultProbeTests)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 testName)
    list(GET fields 1 systems)
    list(GET fields 2 scenario)
    list(GET fields 3 expectation)
    list(GET fields 4 appleExpectation)
    list(GET fields 5 output)
    if(NOT systems IN_LIST faultProbeSystems)
        continue()
    endif()
    if(ISOLINE_TARGET_APPLE AND NOT appleExpectation STREQUAL "-")
        set(expectation "${appleExpectation}")
    endif()
    set(outputArguments)
    if(NOT output STREQUAL "-")
        string(REPLACE "_" " " output "${output}")
        set(outputArguments --output "${output}")
    endif()
    add_test(NAME fault.${testName}
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/expect_fault.py"
                     --expect ${expectation} ${outputArguments} --timeout 20 --skip-status ${faultProbeSkipStatus}
                     -- ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:isoline_fault_probe> ${scenario})
    set(environment "${faultProbeEnvironment}")
    if(DEFINED faultProbeEnvironment_${systems})
        set(environment "${faultProbeEnvironment_${systems}}")
    endif()
    set_tests_properties(fault.${testName} PROPERTIES LABELS "faults;guardpages" TIMEOUT 60
                         ENVIRONMENT "${environment}" SKIP_RETURN_CODE ${faultProbeSkipStatus})
endforeach()

# ControlFlowGuard.cfgRejectsAMidFunctionCall: under enforced Control Flow Guard (a /guard:cf build,
# ISOLINE_CONTROL_FLOW_GUARD, the windows-cfg-cet CI job), an indirect call 16 bytes into the trampoline fails
# fast. Probe first, then require: the scenario exits 8 (ControlFlowGuardNotEnforced) where the build does not
# enforce it, which fails the test rather than skipping it. Labelled windows-enforcement.
if(WIN32 AND ISOLINE_CONTROL_FLOW_GUARD)
    add_test(NAME ControlFlowGuard.cfgRejectsAMidFunctionCall
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/expect_fault.py"
                     --expect windows:0xC0000409 --output "the trampoline is a valid call target" --timeout 20
                     -- $<TARGET_FILE:isoline_fault_probe> cfg-mid-function-call)
    set_tests_properties(ControlFlowGuard.cfgRejectsAMidFunctionCall PROPERTIES
                         LABELS "faults;windows-enforcement" TIMEOUT 60 ENVIRONMENT "${faultProbeEnvironment}")
endif()

# PlatformCodeMemory.btiEnforcedUnderQemu: an indirect branch to a target without a `bti j` pad, in code sealed
# with PROT_BTI, raises SIGILL; one to a padded target lands; and .enforceable says whether this system can
# enforce the pads at all. Probe first, then require: the probe binary asks the processor (HWCAP2_BTI), and
# where BTI is there a seal that leaves the pads unenforced fails, never skips. On Linux arm64 only. Cross-
# compiled, qemu runs it on its `max` CPU, which has BTI: there no skip is allowed at all, so a skip fails the
# test. Natively, a processor without BTI skips, visibly (SkipStatus 4).
if(faultProbePlatformRow STREQUAL "Linux|Arm64")
    set(branchTargetSkip --skip-status 4)
    if(CMAKE_CROSSCOMPILING_EMULATOR)
        set(branchTargetSkip)
    endif()
    foreach(row IN ITEMS "enforceable|exit:0" "padless|signal:ILL" "padded|exit:0")
        string(REPLACE "|" ";" fields "${row}")
        list(GET fields 0 scenario)
        list(GET fields 1 expectation)
        add_test(NAME PlatformCodeMemory.btiEnforcedUnderQemu.${scenario}
                 COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/expect_fault.py"
                         --expect ${expectation} ${branchTargetSkip} --timeout 20
                         -- ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:isoline_branch_target_probe> ${scenario})
        set_tests_properties(PlatformCodeMemory.btiEnforcedUnderQemu.${scenario} PROPERTIES
                             LABELS unit TIMEOUT 60 ENVIRONMENT "QEMU_CPU=max")
        if(branchTargetSkip)
            set_tests_properties(PlatformCodeMemory.btiEnforcedUnderQemu.${scenario} PROPERTIES
                                 SKIP_RETURN_CODE 4)
        endif()
    endforeach()
endif()
