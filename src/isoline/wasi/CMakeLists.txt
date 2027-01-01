# SPDX-License-Identifier: Apache-2.0

# The WASI 0.3 host, isoline::wasi (P14a D4, D8): the host bindings generated from the union world isoline:host/wasi
# (generated/, checked in, D3) and the host that implements them over injected services. It links the component
# model and core-cpp's fs, net, async and base: no OpenSSL, no core::http and no WIT reader.
#
# The generated sources of every package but wasi:http, which isoline_wasi_http (http/, P14b) compiles.
file(GLOB_RECURSE isolineWasiGeneratedSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/generated/*.cpp")
file(GLOB_RECURSE isolineWasiGeneratedHeaders CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/generated/*.hpp")
set(isolineWasiHttpSources ${isolineWasiGeneratedSources})
list(FILTER isolineWasiHttpSources INCLUDE REGEX "/generated/http/")
list(FILTER isolineWasiGeneratedSources EXCLUDE REGEX "/generated/http/")
set(isolineWasiHeaders ${isolineWasiGeneratedHeaders})
list(FILTER isolineWasiHeaders EXCLUDE REGEX "/generated/http/")
set(isolineWasiHttpHeaders ${isolineWasiGeneratedHeaders})
list(FILTER isolineWasiHttpHeaders INCLUDE REGEX "/generated/http/")

add_library(isoline_wasi STATIC)
add_library(isoline::wasi ALIAS isoline_wasi)
# A finished blocking pool runs the work submitted to it on the submitting thread (BlockingExecutor.cpp,
# runInline): a switch site (scripts/check-thread-local.py's SWITCH_SITES), never inlined.
set_property(SOURCE BlockingExecutor.cpp APPEND PROPERTY COMPILE_DEFINITIONS "${ISOLINE_FIBER_SWITCH_SITE_DEFINITION}")
target_sources(isoline_wasi
    PRIVATE
        BlockingExecutor.cpp
        CallRecorder.cpp
        CommandRun.cpp
        LoopTurn.cpp
        NativeWasiServices.cpp
        StandardStreams.cpp
        StoreThread.cpp
        WasiContext.cpp
        WasiHost.cpp
        cli/ErrorMapping.cpp
        cli/HostCli.cpp
        clocks/HostClocks.cpp
        compat/HostIo.cpp
        compat/Wasi029.cpp
        filesystem/ErrorMapping.cpp
        filesystem/HostDescriptor.cpp
        filesystem/HostDirectories.cpp
        filesystem/HostPaths.cpp
        policy/KeyDirectoryGuard.cpp
        policy/NetworkPolicy.cpp
        policy/PolicedConnector.cpp
        policy/PolicedResolver.cpp
        policy/PolicedSocketFactory.cpp
        random/HostRandom.cpp
        sockets/Addresses.cpp
        sockets/ContextQuota.cpp
        sockets/ErrorMapping.cpp
        sockets/HostNameLookup.cpp
        sockets/HostTcpSocket.cpp
        sockets/HostUdpSocket.cpp
        ${isolineWasiGeneratedSources}
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            BlockingExecutor.hpp
            CallRecorder.hpp
            CommandRun.hpp
            DriveHook.hpp
            Grants.hpp
            HostBytes.hpp
            HostFailures.hpp
            LoopTurn.hpp
            Pump.hpp
            SlotQueue.hpp
            cli/ErrorMapping.hpp
            cli/HostCli.hpp
            clocks/HostClocks.hpp
            compat/HostIo.hpp
            compat/Wasi029.hpp
            filesystem/ErrorMapping.hpp
            filesystem/HostDescriptor.hpp
            policy/ImplicitBindRows.hpp
            policy/KeyDirectoryGuard.hpp
            policy/NetworkPolicy.hpp
            policy/PolicedConnector.hpp
            policy/PolicedResolver.hpp
            policy/PolicedSocketFactory.hpp
            random/HostRandom.hpp
            sockets/Addresses.hpp
            sockets/ContextQuota.hpp
            sockets/ErrorMapping.hpp
            sockets/HostNameLookup.hpp
            sockets/HostTcpSocket.hpp
            sockets/HostUdpSocket.hpp
            sockets/SocketOptions.hpp
            sockets/TcpStates.hpp
            NativeWasiServices.hpp
            StandardStreams.hpp
            StoreThread.hpp
            WasiContext.hpp
            WasiHost.hpp
            WasiLimits.hpp
            WasiServices.hpp
            ${isolineWasiHeaders})
target_link_libraries(isoline_wasi PUBLIC isoline::component isoline::component_async_task core::async core::base
                                          core::fs core::net core::text)
# The clocks' resolutions, the broken-pipe codes and the sockets' system codes: this operating system's rows.
if(WIN32)
    target_sources(isoline_wasi PRIVATE clocks/ClockResolutionRowsWindows.cpp cli/PipeRowsWindows.cpp
                                        sockets/SocketSystemRowsWindows.cpp)
else()
    target_sources(isoline_wasi PRIVATE clocks/ClockResolutionRowsPosix.cpp cli/PipeRowsPosix.cpp
                                        sockets/SocketSystemRowsPosix.cpp)
endif()
isoline_apply_target_policy(isoline_wasi)
isoline_apply_language_features(isoline_wasi)

# MSVC's object format holds 2^16 sections unless told otherwise; one interface's bindings instantiate more.
if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(isolineWasiBigObjects ${isolineWasiGeneratedSources} ${isolineWasiHttpSources})
    set_source_files_properties(${isolineWasiBigObjects} DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                                PROPERTIES COMPILE_OPTIONS "/bigobj")
endif()

if(ISOLINE_TESTING)
    # The host's unit tests, a binary of their own (label unit), over testing/WasiFixture.hpp.
    file(GLOB_RECURSE isolineWasiTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    # wasi:http's are isoline_wasi_http_test's (http/CMakeLists.txt).
    list(FILTER isolineWasiTestSources EXCLUDE REGEX "/http/[^/]*_test\\.cpp$")
    # The escape cases' swap (testing/SwapRows.hpp): Linux exchanges atomically, every other system renames.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(isolineWasiSwapRows testing/SwapRowsLinux.cpp)
    else()
        set(isolineWasiSwapRows testing/SwapRowsRenames.cpp)
    endif()
    # The mechanical 100 % check's static half (P14a D11, Task 19) reads the vendored WIT from the source tree.
    add_executable(isoline_wasi_test ${isolineWasiTestSources} ${isolineWasiSwapRows}
                                     "${PROJECT_SOURCE_DIR}/tests/wasi/Coverage_test.cpp")
    # isoline::symbols shows the variables of the SDK's program (ComponentDebug_test.cpp).
    target_link_libraries(isoline_wasi_test PRIVATE isoline::wasi isoline::wit isoline::symbols isoline_file_testing
                                                    isoline::component_text isoline::text core::net core::testing
                                                    Catch2::Catch2WithMain)
    target_compile_definitions(isoline_wasi_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_wasi_test TEST)
    add_test(NAME isoline_wasi_test COMMAND isoline_wasi_test)
    set_tests_properties(isoline_wasi_test PROPERTIES LABELS unit TIMEOUT 300)

    # wasi-no-ambient-io (D8, D9): nothing in src/isoline/wasi/ reads the clock, randomness, the environment or the
    # file system but through WasiServices.
    add_test(NAME wasi-no-ambient-io
             COMMAND ${CMAKE_COMMAND} "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
                     -P "${PROJECT_SOURCE_DIR}/tests/wasi/lint-ambient-io.cmake")
    set_tests_properties(wasi-no-ambient-io PROPERTIES LABELS lint TIMEOUT 60)
    # Lint.noDirectNetworkFactories (P14b D3): the lint refuses a socket, a resolver or a connector made past the
    # policed seams, and lets the seams make them.
    add_test(NAME Lint.noDirectNetworkFactories
             COMMAND ${CMAKE_COMMAND} "-DLINT=${PROJECT_SOURCE_DIR}/tests/wasi/lint-ambient-io.cmake"
                     "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/lint-network"
                     -P "${PROJECT_SOURCE_DIR}/tests/wasi/LintAmbientIo_test.cmake")
    set_tests_properties(Lint.noDirectNetworkFactories PROPERTIES LABELS lint TIMEOUT 60)

    # WasiBindings.compileClean (D3, D4): every generated header compiled alone, one translation unit each, and
    # wasi:http's sources, under the build's warnings, -Werror and clang-tidy. A header that does not include what
    # it uses, or code the front end warns about, breaks the build.
    set(isolineWasiHeaderUnits "")
    foreach(header IN LISTS isolineWasiGeneratedHeaders)
        cmake_path(RELATIVE_PATH header BASE_DIRECTORY "${PROJECT_SOURCE_DIR}/src" OUTPUT_VARIABLE included)
        string(MAKE_C_IDENTIFIER "${included}" unit)
        set(unitPath "${CMAKE_CURRENT_BINARY_DIR}/bindings-check/${unit}.cpp")
        set(unitText "// The header alone (WasiBindings.compileClean).\n#include <${included}>\n")
        if(EXISTS "${unitPath}")
            file(READ "${unitPath}" existing)
        else()
            set(existing "")
        endif()
        if(NOT existing STREQUAL unitText)
            file(WRITE "${unitPath}" "${unitText}")
        endif()
        list(APPEND isolineWasiHeaderUnits "${unitPath}")
    endforeach()
    add_library(isoline_wasi_bindings_check OBJECT ${isolineWasiHeaderUnits} ${isolineWasiHttpSources})
    target_include_directories(isoline_wasi_bindings_check PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(isoline_wasi_bindings_check PRIVATE isoline::component isoline::component_async_task
                                                              core::async)
    isoline_apply_target_policy(isoline_wasi_bindings_check)
    if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(isoline_wasi_bindings_check PRIVATE /bigobj)
    endif()

    # WasiBindings.noInternalLinkage (D4): a generated header defines no entity of internal linkage, so that the
    # C++ module (P18) can export it: no namespace-scope `static`, no unnamed namespace (the headers' text), and
    # no local symbol in the one-header objects (nm). Where no nm reads the objects (an MSVC front end), the text.
    list(JOIN isolineWasiGeneratedHeaders "|" isolineWasiHeaderList)
    if(CMAKE_NM AND NOT (MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"))
        set(isolineWasiNm "${CMAKE_NM}")
    else()
        set(isolineWasiNm "")
    endif()
    add_test(NAME WasiBindings.noInternalLinkage
             COMMAND ${CMAKE_COMMAND} "-DHEADERS=${isolineWasiHeaderList}" "-DNM=${isolineWasiNm}"
                     "-DOBJECTS=$<JOIN:$<TARGET_OBJECTS:isoline_wasi_bindings_check>,|>"
                     -P "${PROJECT_SOURCE_DIR}/tests/wasi/NoInternalLinkage_test.cmake")
    set_tests_properties(WasiBindings.noInternalLinkage PROPERTIES LABELS lint)

    # The generated bindings against their descriptors (P19 Task 14), only where reflection is native: every
    # generated header, read through one umbrella, and meta/reflection/WitBindingsCheck.cpp's static_assert over
    # isoline::wasi::generated. Compile-only, as the enum-table checks are.
    isoline_add_reflection_check(isoline_wasi_bindings_reflection_check
        SOURCES "${PROJECT_SOURCE_DIR}/src/isoline/meta/reflection/WitBindingsCheck.cpp"
        LINK_LIBRARIES isoline::component isoline::component_async_task core::async)
    if(TARGET isoline_wasi_bindings_reflection_check)
        set(isolineWasiBindingsUmbrella
            "// Generated from src/isoline/wasi/generated/ (src/isoline/wasi/CMakeLists.txt).\n#pragma once\n")
        foreach(header IN LISTS isolineWasiGeneratedHeaders)
            cmake_path(RELATIVE_PATH header BASE_DIRECTORY "${PROJECT_SOURCE_DIR}/src" OUTPUT_VARIABLE included)
            string(APPEND isolineWasiBindingsUmbrella "#include <${included}>\n")
        endforeach()
        set(isolineWasiBindingsUmbrellaDirectory "${CMAKE_CURRENT_BINARY_DIR}/isoline_wasi_bindings_reflection_check.headers")
        file(CONFIGURE OUTPUT "${isolineWasiBindingsUmbrellaDirectory}/isoline/meta/reflection/WitBindingsHeaders.hpp"
             CONTENT "${isolineWasiBindingsUmbrella}" @ONLY)
        target_include_directories(isoline_wasi_bindings_reflection_check
                                   PRIVATE "${isolineWasiBindingsUmbrellaDirectory}" "${PROJECT_SOURCE_DIR}/src")
    endif()
endif()

# The checked-in bindings are the generator's output for the vendored WIT (D3). The target rewrites them; the test
# (label lint) regenerates them into the build tree and fails on any difference. A cross build runs neither: its tool
# is a foreign binary.
if(NOT CMAKE_CROSSCOMPILING)
    set(isolineWasiBindingsCommand
        ${CMAKE_COMMAND} "-DTOOL=$<TARGET_FILE:isoline-wit-generator>" "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}")
    add_custom_target(wasi-bindings-regenerate
        COMMAND ${isolineWasiBindingsCommand} "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/bindings-regenerate" -DMODE=write
                -P "${PROJECT_SOURCE_DIR}/tests/wasi/WasiBindings_test.cmake"
        DEPENDS isoline-wit-generator
        COMMENT "Regenerating src/isoline/wasi/generated/"
        VERBATIM)
    if(ISOLINE_TESTING)
        add_test(NAME wasi-bindings-up-to-date
                 COMMAND ${isolineWasiBindingsCommand} "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/bindings-up-to-date"
                         -DMODE=check -P "${PROJECT_SOURCE_DIR}/tests/wasi/WasiBindings_test.cmake")
        set_tests_properties(wasi-bindings-up-to-date PROPERTIES LABELS lint TIMEOUT 120)
    endif()
endif()

# wasi:http (P14b): its own target, the only WASI one that links core::http.
add_subdirectory(http)
