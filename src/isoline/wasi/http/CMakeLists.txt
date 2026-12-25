# SPDX-License-Identifier: Apache-2.0

# The wasi:http host, isoline::wasi_http (P14b D3, D5-D7): wasi:http's generated bindings and the host that
# implements them over core::http. The only WASI target that links core::http; isoline_wasi links neither it
# nor OpenSSL.
add_library(isoline_wasi_http STATIC)
add_library(isoline::wasi_http ALIAS isoline_wasi_http)
target_sources(isoline_wasi_http
    PRIVATE
        Bodies.cpp
        ComponentNetwork.cpp
        ErrorMapping.cpp
        HostClient.cpp
        HostFields.cpp
        HostMessages.cpp
        HostService.cpp
        WasiHttp.cpp
        ${isolineWasiHttpSources}
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Bodies.hpp
            ComponentNetwork.hpp
            ErrorMapping.hpp
            Guarded.hpp
            HostClient.hpp
            HostFields.hpp
            HostMessages.hpp
            HostService.hpp
            WasiHttp.hpp
            ${isolineWasiHttpHeaders})
target_link_libraries(isoline_wasi_http PUBLIC isoline::wasi core::http)
# The client TLS context (D8): core-cpp's core::net_tls under ISOLINE_WITH_TLS, else none (https fails with
# configuration-error). One CMake-selected source decides, never an #ifdef.
if(ISOLINE_WITH_TLS)
    if(NOT TARGET core::net_tls)
        message(FATAL_ERROR "ISOLINE_WITH_TLS needs core-cpp's core::net_tls: a core-cpp built with CORE_CPP_WITH_TLS.")
    endif()
    target_sources(isoline_wasi_http PRIVATE ClientTls.cpp)
    target_link_libraries(isoline_wasi_http PUBLIC core::net_tls)
else()
    target_sources(isoline_wasi_http PRIVATE ClientTlsNone.cpp)
endif()
isoline_apply_target_policy(isoline_wasi_http)
isoline_apply_language_features(isoline_wasi_http)

if(ISOLINE_TESTING)
    # The wasi:http host's unit tests, a binary of their own (label unit), over HttpTestRig.hpp and the WASI
    # host's testing/ fixtures.
    file(GLOB isolineWasiHttpTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    # The TLS cases (label tls) need a TLS build.
    if(NOT ISOLINE_WITH_TLS)
        list(FILTER isolineWasiHttpTestSources EXCLUDE REGEX "/Tls_test\\.cpp$")
    endif()
    # The mechanical 100 % check's static half for wasi:sockets and wasi:http (P14b Task 18) reads the dummy worlds
    # from the source tree.
    add_executable(isoline_wasi_http_test ${isolineWasiHttpTestSources}
                                          "${PROJECT_SOURCE_DIR}/tests/wasi/CoverageHttp_test.cpp")
    target_link_libraries(isoline_wasi_http_test PRIVATE isoline::wasi_http isoline::component_text isoline::text
                                                         isoline_file_testing core::net core::testing
                                                         Catch2::Catch2WithMain)
    # The service cases run the pinned wasi-testsuite's http-service guests where the target
    # wasi-testsuite-fetch put them, and skip without them (an offline build fetches nothing).
    # tests/wasi/ declares the cache entry after this directory; its default is the same.
    set(isolineWasiTestsuiteDir "${ISOLINE_WASI_TESTSUITE_DIR}")
    if(NOT isolineWasiTestsuiteDir)
        set(isolineWasiTestsuiteDir "${CMAKE_BINARY_DIR}/wasi-testsuite")
    endif()
    target_compile_definitions(isoline_wasi_http_test PRIVATE ISOLINE_WASI_TESTSUITE_DIR="${isolineWasiTestsuiteDir}"
                                                              ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_wasi_http_test TEST)
    add_test(NAME isoline_wasi_http_test COMMAND isoline_wasi_http_test)
    if(ISOLINE_WITH_TLS)
        set_tests_properties(isoline_wasi_http_test PROPERTIES LABELS "unit;tls" TIMEOUT 300)
    else()
        set_tests_properties(isoline_wasi_http_test PROPERTIES LABELS unit TIMEOUT 300)
    endif()
endif()
