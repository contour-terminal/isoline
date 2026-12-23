# SPDX-License-Identifier: Apache-2.0
#
# Lint.noDirectNetworkFactories (P14b D3, Task 5): wasi-no-ambient-io refuses a source of src/isoline/wasi/ that
# opens a socket, builds a resolver or makes a connector past the policed seams, and lets the seams themselves.
# Each row is "relative source@its text@the finding expected, or nothing for a clean tree".
#
#   cmake -DLINT=<lint-ambient-io.cmake> -DSCRATCH=<directory> -P LintAmbientIo_test.cmake

set(caseRows
    "sockets/HostTcpSocket.cpp@auto socket = core::net::openTcpSocket(loop, family)@a socket past the policed factory"
    "sockets/HostUdpSocket.cpp@auto socket = core::net::openAsyncDatagramSocket(loop, family)@a socket past the policed factory"
    "sockets/HostTcpSocket.cpp@co_await core::net::connect(&loop, host, port)@a socket past the policed factory"
    "sockets/HostNameLookup.cpp@auto resolver = core::net::ExecutorAddressResolver { blocking, inner }@a resolver past the policed one"
    "http/HostClient.cpp@auto connector = core::net::makeConnector(loop)@a connection past the policed connector"
    "policy/PolicedSocketFactory.cpp@auto socket = core::net::openTcpSocket(loop, family)@"
    "NativeWasiServices.cpp@auto resolver = core::net::ExecutorAddressResolver { blocking, inner }@")

set(failures "")
set(index 0)
foreach(row IN LISTS caseRows)
    math(EXPR index "${index} + 1")
    string(REPLACE "@" ";" parts "${row}")
    list(GET parts 0 source)
    list(GET parts 1 text)
    list(LENGTH parts count)
    set(expected "")
    if(count GREATER 2)
        list(GET parts 2 expected)
    endif()
    set(root "${SCRATCH}/case-${index}")
    file(REMOVE_RECURSE "${root}")
    file(WRITE "${root}/${source}" "${text};\n")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DROOT=${root}" -P "${LINT}"
                    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(expected STREQUAL "")
        if(NOT result EQUAL 0)
            string(APPEND failures "  ${source}: refused, but it is a seam:\n${output}\n")
        endif()
    elseif(result EQUAL 0)
        string(APPEND failures "  ${source}: '${text}' passed the lint\n")
    elseif(NOT output MATCHES "${expected}")
        string(APPEND failures "  ${source}: refused without '${expected}':\n${output}\n")
    endif()
endforeach()
if(failures)
    message(FATAL_ERROR "Lint.noDirectNetworkFactories:\n${failures}")
endif()
