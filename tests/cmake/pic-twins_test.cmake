# SPDX-License-Identifier: Apache-2.0
#
# cmake/IsolinePicTwins.cmake over libraries whose directory generates a header, as libunicode's does with its tables:
# building a twin alone, in a fresh tree, generates the header first.
#
#   cmake -DWORK_DIR=<dir> -DMODULE_DIR=<cmake/> -DNINJA=<ninja> -DCOMPILER=<c++> -P pic-twins_test.cmake

cmake_minimum_required(VERSION 3.25)

file(REMOVE_RECURSE "${WORK_DIR}")
# As in libunicode, `user` includes a header that the library it links, `tables`, lists among its sources.
file(WRITE "${WORK_DIR}/original/CMakeLists.txt" [[
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/tables.h"
                   COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/tables.in"
                           "${CMAKE_CURRENT_BINARY_DIR}/tables.h")
add_library(tables STATIC tables.cpp "${CMAKE_CURRENT_BINARY_DIR}/tables.h")
target_include_directories(tables PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
add_library(user STATIC user.cpp)
target_link_libraries(user PUBLIC tables)
]])
file(WRITE "${WORK_DIR}/original/tables.in" "inline constexpr int Table = 1;\n")
file(WRITE "${WORK_DIR}/original/tables.cpp" "#include \"tables.h\"\nint table() { return Table; }\n")
file(WRITE "${WORK_DIR}/original/user.cpp" "#include \"tables.h\"\nint user() { return Table; }\n")
file(WRITE "${WORK_DIR}/twins/CMakeLists.txt" "include(IsolinePicTwins)\nisoline_pic_twins(user tables)\n")
file(WRITE "${WORK_DIR}/CMakeLists.txt" [[
cmake_minimum_required(VERSION 3.25)
project(PicTwins LANGUAGES CXX)
add_subdirectory(original)
add_subdirectory(twins)
]])

foreach(twin IN ITEMS tables_pic user_pic)
    set(build "${WORK_DIR}/build-${twin}")
    foreach(step IN ITEMS configure build)
        if(step STREQUAL "configure")
            set(command -S "${WORK_DIR}" -B "${build}" -G Ninja "-DCMAKE_MAKE_PROGRAM=${NINJA}"
                        "-DCMAKE_CXX_COMPILER=${COMPILER}" "-DCMAKE_MODULE_PATH=${MODULE_DIR}")
        else()
            set(command --build "${build}" --target ${twin})
        endif()
        execute_process(COMMAND "${CMAKE_COMMAND}" ${command} RESULT_VARIABLE status
                        OUTPUT_VARIABLE output ERROR_VARIABLE output)
        if(NOT status EQUAL 0)
            message(FATAL_ERROR "pic-twins_test: the ${step} of ${twin} alone failed:\n${output}")
        endif()
    endforeach()
endforeach()
file(REMOVE_RECURSE "${WORK_DIR}")
message(STATUS "pic-twins_test: each twin builds alone")
