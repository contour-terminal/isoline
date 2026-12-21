# SPDX-License-Identifier: Apache-2.0

# The wasi:http host, isoline::wasi_http (P14b D3, D5-D7): wasi:http's generated bindings and the host that
# implements them over core::http. The only WASI target that links core::http; isoline_wasi links neither it
# nor OpenSSL.
add_library(isoline_wasi_http STATIC)
add_library(isoline::wasi_http ALIAS isoline_wasi_http)
target_sources(isoline_wasi_http
    PRIVATE
        Bodies.cpp
        ErrorMapping.cpp
        HostFields.cpp
        HostMessages.cpp
        WasiHttp.cpp
        ${isolineWasiHttpSources}
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Bodies.hpp
            ErrorMapping.hpp
            Guarded.hpp
            HostFields.hpp
            HostMessages.hpp
            WasiHttp.hpp
            ${isolineWasiHttpHeaders})
target_link_libraries(isoline_wasi_http PUBLIC isoline::wasi core::http)
isoline_apply_target_policy(isoline_wasi_http)
isoline_apply_language_features(isoline_wasi_http)

if(ISOLINE_TESTING)
    # The wasi:http host's unit tests, a binary of their own (label unit), over HttpTestRig.hpp and the WASI
    # host's testing/ fixtures.
    file(GLOB isolineWasiHttpTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_wasi_http_test ${isolineWasiHttpTestSources})
    target_link_libraries(isoline_wasi_http_test PRIVATE isoline::wasi_http isoline::component_text isoline::text
                                                         isoline_file_testing core::net core::testing
                                                         Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_wasi_http_test TEST)
    add_test(NAME isoline_wasi_http_test COMMAND isoline_wasi_http_test)
    set_tests_properties(isoline_wasi_http_test PROPERTIES LABELS unit TIMEOUT 300)
endif()
